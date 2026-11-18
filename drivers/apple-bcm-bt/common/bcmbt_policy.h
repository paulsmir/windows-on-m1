/* SPDX-License-Identifier: MIT */
/*
 * Radio policy for HCI commands written by the host stack (BthX WRITE_HCI) — DEFAULT DENY.
 *
 * In RECEIVE_ONLY mode (DISCOVERY and PAIRING widen it, see the tiers below) a stack command reaches the chip only if its opcode is on the
 * allow-list (bcmbt_policy.c) and, for the few conditional entries, its parameters pass:
 *   - Write_Scan_Enable only with value 0 (no inquiry/page scan),
 *   - LE scan enable (legacy/extended) only to disable, or to enable a PASSIVE scan when
 *     the user's B6a yes is staged (passive_scan_allowed),
 *   - LE scan parameters pass; their scan type (passive/active) is recorded only when the
 *     controller answers the parameter command with Command Complete status 0 (fed through
 *     bcmbt_policy_event); a failed or refused parameter command leaves the previous type.
 *     Until a type is confirmed (at start and after an admitted Reset) an LE scan enable is
 *     refused: no local source states the controller default as passive (0.0.7.0).
 * Every other opcode — all of Link Control except the two cancels, Link Policy except the
 * local defaults, Status, Testing, every command addressed to a connection, every
 * advertising/inquiry/paging/connection command and the whole vendor range 0xFC00-0xFFFF —
 * is answered locally with status 0x0C Command Disallowed and never reaches the chip.
 * The driver's own vendor setup (calibration, PTB, BD address) does not pass through here.
 *
 * Opcode numbers: Apple IOBluetooth SDK header Bluetooth.h (macOS 15.5 SDK on the build
 * host), kBluetoothHCICommand* = BluetoothHCIMakeCommandOpCode(group, command); checked
 * by tests/test_bt_bcmbt.py against that header when it is present.
 */
#ifndef BCMBT_POLICY_H
#define BCMBT_POLICY_H

#include "bcmbt_wire.h"
#include "bcmbt_conn.h"

/* Radio tiers (registry RadioPolicy, same numbers; any other value = RECEIVE_ONLY):
 *   1 RECEIVE_ONLY  allow-list below (default)
 *   2 DISCOVERY     + Inquiry (+ Write Inquiry Response Transmit Power), LE active scan; still no advertising, no non-zero
 *                     Write_Scan_Enable, no connection, no vendor command
 *   3 PAIRING       + DISCOVERY + BR/EDR create/accept/reject connection, disconnect,
 *                     authentication, encryption, link-key/PIN/SSP replies, remote name
 *                     and remote feature reads, link policy of a connection; LE create
 *                     connection, connection update, start encryption, LTK replies,
 *                     P-256/DHKey (SMP), data length, PHY, Read Encryption Key Size;
 *                     Write/Delete Stored Link Key, Send Keypress Notification;
 *                     sniff / exit sniff / sniff subrating, switch role, link supervision and
 *                     automatic flush timeouts of an existing link (0.0.14.0);
 *                     Accept_Connection_Request only for a pending ACL request (0.0.10.0); Write_Scan_Enable 0 or 2
 *                     (page scan: connectable, not discoverable); still no advertising,
 *                     no inquiry scan, no SCO/eSCO, no vendor command
 *   0 OPEN          everything (vendor range and advertising included)
 * Every tier below OPEN: Set_Event_Filter never sets connection auto-accept; refusals echo
 * the controller's remaining command credit (0.0.10.0 cross-review) and, for a Command
 * Complete, the opcode's full return-parameter length (0.0.15.0).
 * PAIRING also admits the pure link reads LE Read Channel Map, Read RSSI, Get Link Quality,
 * Read Transmit Power Level (0.0.15.0, EXP2664).
 *   4 HOST (0.0.20.0, architect decision 2026-11-18 under the owner's delegation) = PAIRING +
 *                     Write_Scan_Enable any value 0-3 (inquiry scan: discoverable), Write
 *                     Current IAC LAP, LE legacy advertising (parameters, data, scan response
 *                     data, enable), LE extended advertising (set random address, parameters,
 *                     data, scan response data, enable), LE Read Peer/Local Resolvable Address.
 *                     Still refused: vendor range, test commands, periodic advertising and
 *                     sync, CTE, isochronous, connectionless peripheral broadcast / sync
 *                     train, SCO/eSCO.
 * (0.0.8.0, architect order after EXP2596.) */
typedef enum {
    BCMBT_POLICY_OPEN = 0,
    BCMBT_POLICY_RECEIVE_ONLY = 1,
    BCMBT_POLICY_DISCOVERY = 2,
    BCMBT_POLICY_PAIRING = 3,
    BCMBT_POLICY_HOST = 4,        /* 0.0.20.0: full host, see below */
} bcmbt_policy_mode;

/* Registry value -> mode; unknown values fall back to RECEIVE_ONLY. */
bcmbt_policy_mode bcmbt_policy_mode_from_reg(uint32_t v);

typedef struct bcmbt_policy {
    bcmbt_policy_mode mode;
    uint8_t passive_scan_allowed; /* user's B6a yes: passive LE scan may be enabled */
    /* LE scan type, legacy (0x200B) and extended (0x2041): known = confirmed by the
     * controller (Command Complete status 0); active = confirmed type is active;
     * pend_n = admitted parameter commands without a Command Complete yet;
     * pend_active = any of them asked for an active scan (conservative OR). */
    uint8_t legacy_known, legacy_active, legacy_pend_n, legacy_pend_active;
    uint8_t ext_known, ext_active, ext_pend_n, ext_pend_active;
    uint32_t refused;             /* commands refused (receipt) */
    /* HCI command flow control (0.0.10.0): last Num_HCI_Command_Packets from the
     * controller and the commands admitted to it since; a refusal echoes the difference */
    uint8_t ncmd_last, sent_since;
    uint32_t ev_gen;              /* Command Complete/Status events seen (credit epochs) */
    const uint8_t *cur_cmd;       /* command under check (refusal echo), NULL outside */
    size_t cur_len;
    uint32_t scan_en_req[4];      /* Write_Scan_Enable requests by value (receipt, 0.0.12.0) */
    bcmbt_conn conn;              /* pending incoming connection requests (bcmbt_conn.h) */
    struct {                      /* receipts (0.0.14.0), counts only */
        uint32_t conn_req[4];     /* Connection Request events by Link_Type: SCO, ACL, eSCO, other */
        uint32_t conn_complete_ok, le_conn_complete_ok, accept_admitted;
        uint32_t mode_change[4];  /* Mode Change events by Current_Mode: active, hold, sniff, other */
        uint32_t le_coded_asked;  /* admitted LE commands asking for the Coded PHY */
        uint32_t le_ext_cmds;     /* admitted LE extended scan / create connection commands */
        uint32_t le_ext_adv_reports; /* LE Extended Advertising Report events */
    } diag;
} bcmbt_policy;
uint8_t bcmbt_policy_credit(const bcmbt_policy *p);
/* Credit epoch of an admitted command: take it under the same lock as bcmbt_policy_check,
 * and pass it to bcmbt_policy_send_failed when the admitted command never reached the
 * controller (ring full, device stopped): the command is un-counted unless a controller
 * credit event has arrived since, which already excluded it (0.0.11.0, re-review 1a). */
uint32_t bcmbt_policy_credit_epoch(const bcmbt_policy *p);
void bcmbt_policy_send_failed(bcmbt_policy *p, uint32_t epoch);
/* Power loss / D0Exit: no request is pending any more and the controller is re-set up:
 * pending-connection table cleared, credit back to the post-setup 1. */
void bcmbt_policy_power_reset(bcmbt_policy *p);

/* Rule of an allow-list entry. */
enum {
    BCMBT_ALLOW = 0,          /* passes unconditionally */
    BCMBT_ALLOW_SCAN_OFF,     /* Write_Scan_Enable: value 0 only */
    BCMBT_ALLOW_LE_SCAN_EN,   /* LE Set Scan Enable: disable, or passive with the B6a yes */
    BCMBT_ALLOW_LE_XSCAN_EN,  /* LE Set Extended Scan Enable: same */
    BCMBT_ALLOW_LE_SCAN_PRM,  /* LE Set Scan Parameters: tracked */
    BCMBT_ALLOW_LE_XSCAN_PRM, /* LE Set Extended Scan Parameters: tracked, must parse */
    BCMBT_ALLOW_EVENT_FILTER, /* Set_Event_Filter: no connection auto-accept (0.0.10.0) */
    BCMBT_ALLOW_ACCEPT_ACL,   /* Accept_Connection_Request: remembered ACL request only */
};

typedef struct bcmbt_allow {
    uint16_t opcode;
    uint8_t rule;
    const char *sdk_name;     /* kBluetoothHCICommand<name> in IOBluetooth Bluetooth.h;
                               * "-Name" = not in that header, source given at the entry */
} bcmbt_allow;

const bcmbt_allow *bcmbt_policy_allow_list(size_t *count);
/* Entries a tier adds on top of the lower tiers (DISCOVERY, PAIRING); NULL/0 otherwise. */
const bcmbt_allow *bcmbt_policy_tier_list(bcmbt_policy_mode tier, size_t *count);

void bcmbt_policy_init(bcmbt_policy *p, bcmbt_policy_mode mode, int passive_scan_allowed);

/* Inspects one raw HCI command (opcode le16, plen, params).  Returns 1 = send it,
 * 0 = refused: *resp (cap >= BCMBT_POLICY_RESP_MAX) holds the synthesized event (raw, no H4 byte) and
 * *resp_len its length; BCMBT_E_INVAL when *resp cannot be built.  A malformed command
 * is refused in RECEIVE_ONLY mode. */
int bcmbt_policy_check(bcmbt_policy *p, const uint8_t *cmd, size_t len,
                       uint8_t *resp, size_t cap, size_t *resp_len);   /* cap >= BCMBT_POLICY_RESP_MAX */

/* An event from the controller (raw, no H4 byte; never a synthesized refusal): a Command
 * Complete of LE Set (Extended) Scan Parameters records the scan type on status 0. */
void bcmbt_policy_event(bcmbt_policy *p, const uint8_t *ev, size_t len);

/* Which event a refusal uses: 1 = Command Status, 0 = Command Complete. */
int bcmbt_policy_refusal_is_status(uint16_t opcode);
/* Shape of a refusal (0.0.15.0): returns 1 for Command Status; else 0 with *extra = return
 * parameter bytes after Status and *echo = what of the command is copied right after it. */
enum { BCMBT_ECHO_NONE = 0, BCMBT_ECHO_HANDLE = 1, BCMBT_ECHO_BDADDR = 2 };
int bcmbt_policy_refusal_layout(uint16_t opcode, uint8_t *extra, uint8_t *echo);
#define BCMBT_POLICY_RESP_MAX 32u   /* largest synthesized refusal event */

#define BCMBT_HCI_STATUS_COMMAND_DISALLOWED 0x0cu

#endif
