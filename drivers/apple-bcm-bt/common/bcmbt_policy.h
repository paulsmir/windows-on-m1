/* SPDX-License-Identifier: MIT */
/*
 * Radio transmit policy for HCI commands written by the host stack (BthX WRITE_HCI).
 *
 * Purpose: let the Windows Bluetooth stack own the controller (B5/B6) while the radio
 * may not transmit (user decision pending).  In RECEIVE_ONLY mode every command that
 * starts a transmission, or makes the controller answer others (inquiry/page scan),
 * is refused before it reaches the chip and the stack gets the response the Core
 * specification defines for a refused command: status 0x0C "Command Disallowed",
 * in a Command Status event for commands answered by Command Status, else in a
 * Command Complete event.  Opcode values: Bluetooth Core specification, Vol 4 Part E §7.
 *
 * Stateful only for scanning: LE scan enable is allowed when the last scan parameters
 * chose passive scanning on every PHY.
 */
#ifndef BCMBT_POLICY_H
#define BCMBT_POLICY_H

#include "bcmbt_wire.h"

typedef enum { BCMBT_POLICY_OPEN = 0, BCMBT_POLICY_RECEIVE_ONLY = 1 } bcmbt_policy_mode;

typedef struct bcmbt_policy {
    bcmbt_policy_mode mode;
    uint8_t legacy_scan_active;   /* last LE Set Scan Parameters: 1 = active */
    uint8_t ext_scan_active;      /* last LE Set Extended Scan Parameters: any PHY active */
    uint32_t refused;             /* commands refused (receipt) */
} bcmbt_policy;

void bcmbt_policy_init(bcmbt_policy *p, bcmbt_policy_mode mode);

/* Inspects one raw HCI command (opcode le16, plen, params).  Returns 1 = send it,
 * 0 = refused: *resp (cap >= 6) holds the synthesized event (raw, no H4 byte) and
 * *resp_len its length; BCMBT_E_INVAL for a malformed command.  Malformed commands
 * are refused in RECEIVE_ONLY mode as well (a parameter we cannot read could enable
 * transmission). */
int bcmbt_policy_check(bcmbt_policy *p, const uint8_t *cmd, size_t len,
                       uint8_t *resp, size_t cap, size_t *resp_len);

#define BCMBT_HCI_STATUS_COMMAND_DISALLOWED 0x0cu

#endif
