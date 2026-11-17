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
    { OP(0x03, 0x0005), BCMBT_ALLOW, "SetEventFilter" },
    { OP(0x03, 0x0009), BCMBT_ALLOW, "ReadPINType" },
    { OP(0x03, 0x000A), BCMBT_ALLOW, "WritePINType" },
    { OP(0x03, 0x000D), BCMBT_ALLOW, "ReadStoredLinkKey" },
    { OP(0x03, 0x0011), BCMBT_ALLOW, "WriteStoredLinkKey" },
    { OP(0x03, 0x0012), BCMBT_ALLOW, "DeleteStoredLinkKey" },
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

const bcmbt_allow *bcmbt_policy_allow_list(size_t *count)
{
    if (count)
        *count = sizeof(allow) / sizeof(allow[0]);
    return allow;
}

/* Refusal event: Link Control commands and the LE commands that start a procedure answer
 * with Command Status; everything else with Command Complete.  (Inference from the SDK
 * command names; a host treats either with a non-zero status as the command's failure.) */
int bcmbt_policy_refusal_is_status(uint16_t op)
{
    static const uint16_t le_status[] = {
        OP(0x08, 0x000D), OP(0x08, 0x0013), OP(0x08, 0x0016), OP(0x08, 0x0019), OP(0x08, 0x0025),
        OP(0x08, 0x0026), OP(0x08, 0x0032), OP(0x08, 0x0043), OP(0x08, 0x0044),
    };
    size_t i;
    if ((op >> 10) == 0x01)
        return 1;
    for (i = 0; i < sizeof(le_status) / sizeof(le_status[0]); i++)
        if (le_status[i] == op)
            return 1;
    return 0;
}

static int synth(uint16_t opcode, uint8_t *resp, size_t cap, size_t *len)
{
    if (!resp || !len || cap < 6)
        return BCMBT_E_INVAL;
    if (bcmbt_policy_refusal_is_status(opcode)) {
        resp[0] = 0x0f; resp[1] = 4; resp[2] = BCMBT_HCI_STATUS_COMMAND_DISALLOWED; resp[3] = 1;
        bcmbt_put16(resp + 4, opcode);
    } else {
        resp[0] = 0x0e; resp[1] = 4; resp[2] = 1;
        bcmbt_put16(resp + 3, opcode);
        resp[5] = BCMBT_HCI_STATUS_COMMAND_DISALLOWED;
    }
    *len = 6;
    return 0;
}

void bcmbt_policy_init(bcmbt_policy *p, bcmbt_policy_mode mode, int passive_scan_allowed)
{
    memset(p, 0, sizeof(*p));
    p->mode = mode;
    p->passive_scan_allowed = passive_scan_allowed ? 1u : 0u;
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
    if (!p || !ev || bcmbt_hci_parse_cmd_event(ev, len, &s) != 1)
        return;
    /* only a Command Complete carrying a status byte confirms; a Command Status can only
     * report a failure (it ends that pending command, the recorded type stays) */
    if (s.is_complete ? len < 6 : s.status == 0)
        return;
    if (s.opcode == OP(0x08, 0x000B))
        confirm(&p->legacy_known, &p->legacy_active, &p->legacy_pend_n, &p->legacy_pend_active, s.status);
    else if (s.opcode == OP(0x08, 0x0041))
        confirm(&p->ext_known, &p->ext_active, &p->ext_pend_n, &p->ext_pend_active, s.status);
}

static const bcmbt_allow *lookup(uint16_t op)
{
    size_t i;
    for (i = 0; i < sizeof(allow) / sizeof(allow[0]); i++)
        if (allow[i].opcode == op)
            return &allow[i];
    return NULL;
}

static int refuse(bcmbt_policy *p, uint16_t op, uint8_t *resp, size_t cap, size_t *len)
{
    p->refused++;
    return synth(op, resp, cap, len) == 0 ? 0 : BCMBT_E_INVAL;
}

int bcmbt_policy_check(bcmbt_policy *p, const uint8_t *cmd, size_t len,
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
            if (p->mode == BCMBT_POLICY_RECEIVE_ONLY)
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

    a = lookup(op);
    if (!a)
        return refuse(p, op, resp, cap, resp_len);   /* default deny, vendor range included */
    switch (a->rule) {
    case BCMBT_ALLOW:
    case BCMBT_ALLOW_LE_XSCAN_PRM:
        return 1;
    case BCMBT_ALLOW_LE_SCAN_PRM:
        return plen == 7 ? 1 : refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_SCAN_OFF:
        return (plen == 1 && pr[0] == 0) ? 1 : refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_LE_SCAN_EN:
        if (plen == 2 && (pr[0] == 0 || (p->passive_scan_allowed && p->legacy_known && !p->legacy_active)))
            return 1;
        return refuse(p, op, resp, cap, resp_len);
    case BCMBT_ALLOW_LE_XSCAN_EN:
        if (plen == 6 && (pr[0] == 0 || (p->passive_scan_allowed && p->ext_known && !p->ext_active)))
            return 1;
        return refuse(p, op, resp, cap, resp_len);
    default:
        return refuse(p, op, resp, cap, resp_len);
    }
}
