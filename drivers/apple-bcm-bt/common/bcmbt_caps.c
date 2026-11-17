/* SPDX-License-Identifier: MIT */
/* See bcmbt_caps.h.  Return-parameter layouts: IOBluetooth SDK Bluetooth.h
 * BluetoothHCISupportedCommands (data[64]), BluetoothHCISupportedFeatures (data[8]),
 * BluetoothHCIExtendedFeaturesInfo (page, maxPage, data[8]). */
#include "bcmbt_caps.h"
#include "bcmbt_hci.h"

#include <string.h>

void bcmbt_caps_init(bcmbt_caps *c)
{
    memset(c, 0, sizeof(*c));
}

int bcmbt_caps_bdaddr_event(bcmbt_caps *c, const uint8_t *expect, const uint8_t *ev, size_t len)
{
    bcmbt_cmd_status s;
    if (!c || !ev || bcmbt_hci_parse_cmd_event(ev, len, &s) != 1 || !s.is_complete ||
        len < 6 || s.opcode != 0x1009 || s.status != 0 || s.ret_len < 6)
        return 0;
    if (c->bdaddr_reads != 0xffffffffu)
        c->bdaddr_reads++;
    if (expect) {
        if (memcmp(expect, s.ret, 6) == 0)
            c->bdaddr_same++;
        else
            c->bdaddr_diff++;
    }
    return 1;
}

int bcmbt_caps_event(bcmbt_caps *c, const uint8_t *ev, size_t len)
{
    bcmbt_cmd_status s;
    if (!c || !ev || bcmbt_hci_parse_cmd_event(ev, len, &s) != 1 || !s.is_complete ||
        len < 6 || s.status != 0)
        return 0;
    switch (s.opcode) {
    case 0x1002:
        if (s.ret_len < 64)
            return 0;
        memcpy(c->commands, s.ret, 64);
        c->have_commands = 1;
        break;
    case 0x1003:
        if (s.ret_len < 8)
            return 0;
        memcpy(c->features, s.ret, 8);
        c->have_features = 1;
        break;
    case 0x1004:
        if (s.ret_len < 10 || s.ret[0] >= BCMBT_CAPS_EXT_PAGES)
            return 0;
        memcpy(c->ext[s.ret[0]], s.ret + 2, 8);
        c->ext_valid = (uint8_t)(c->ext_valid | (1u << s.ret[0]));
        c->ext_max_page = s.ret[1];
        break;
    case 0x2003:
        if (s.ret_len < 8)
            return 0;
        memcpy(c->le_features, s.ret, 8);
        c->have_le = 1;
        break;
    default:
        return 0;
    }
    if (c->updates != 0xffffffffu)
        c->updates++;
    return 1;
}
