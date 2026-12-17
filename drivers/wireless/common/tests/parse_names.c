/* SPDX-License-Identifier: MIT */
/* Prints bcm_fw_parse_name() for each argument, one line each, so the Python
 * stager's grammar can be checked against the C grammar on the same names. */
#include "../bcm_fw.h"

#include <stdio.h>

static const char *kind_name(bcm_fw_kind k)
{
    switch (k) {
    case BCM_FW_KIND_WLAN_FIRMWARE: return "wlan_firmware";
    case BCM_FW_KIND_WLAN_CLM: return "wlan_clm";
    case BCM_FW_KIND_WLAN_TXCAP: return "wlan_txcap";
    case BCM_FW_KIND_WLAN_NVRAM: return "wlan_nvram";
    case BCM_FW_KIND_BT_FIRMWARE: return "bt_firmware";
    case BCM_FW_KIND_BT_PATCH: return "bt_patch";
    case BCM_FW_KIND_NONE: break;
    }
    return "none";
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        bcm_fw_name n;
        if (bcm_fw_parse_name(argv[i], &n)) {
            printf("none\n");
            continue;
        }
        printf("%s|%s|%s|%s|%s|%s|%s|%s|%s\n", kind_name(n.kind), n.board, n.antenna, n.module,
               n.vendor, n.version, n.chip, n.chiprev, n.date);
    }
    return 0;
}
