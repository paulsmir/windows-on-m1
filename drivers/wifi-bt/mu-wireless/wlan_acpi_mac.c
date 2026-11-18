/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/* D17 Wi-Fi MAC into the wireless SSDT; see wlan_acpi_mac.h. */
#include "wlan_acpi_mac.h"

/* AML of Package () { 0xA5, 0x5A, 0xC3, 0x3C, 0x96, 0x69 }'s elements: BytePrefix + value.
 * generate_pci1_acpi.py WLAN_MAC_PLACEHOLDER; a multicast pattern, never a station address. */
static const uint8_t slot_aml[2 * WLAN_ACPI_MAC_LEN] = {
    0x0A, 0xA5, 0x0A, 0x5A, 0x0A, 0xC3, 0x0A, 0x3C, 0x0A, 0x96, 0x0A, 0x69,
};
/* NameOp + NameSeg "XDSD" */
static const uint8_t name_aml[5] = {0x08, 'X', 'D', 'S', 'D'};

#define ACPI_HEADER_LEN 36u
#define ACPI_CHECKSUM_OFF 9u

static int find_once(const uint8_t *t, size_t len, const uint8_t *pat, size_t plen, size_t *off)
{
    size_t found = 0;
    for (size_t i = ACPI_HEADER_LEN; i + plen <= len; i++) {
        size_t k = 0;
        while (k < plen && t[i + k] == pat[k])
            k++;
        if (k == plen) {
            if (found++)
                return 0;
            *off = i;
        }
    }
    return found == 1;
}

int wlan_acpi_mac_valid(const uint8_t *mac, size_t len)
{
    int any = 0;
    if (!mac || len != WLAN_ACPI_MAC_LEN || (mac[0] & 1))
        return 0;
    for (size_t i = 0; i < len; i++)
        any |= mac[i];
    return any != 0;
}

int wlan_acpi_mac_patch(uint8_t *table, size_t table_len, const uint8_t *mac, size_t mac_len)
{
    size_t slot = 0, name = 0;
    uint32_t stated;
    uint8_t sum = 0;

    if (!wlan_acpi_mac_valid(mac, mac_len))
        return WLAN_ACPI_MAC_E_ADDRESS;
    if (!table || table_len < ACPI_HEADER_LEN)
        return WLAN_ACPI_MAC_E_TABLE;
    stated = (uint32_t)table[4] | (uint32_t)table[5] << 8 | (uint32_t)table[6] << 16 |
             (uint32_t)table[7] << 24;
    if (stated != table_len)
        return WLAN_ACPI_MAC_E_TABLE;
    if (!find_once(table, table_len, slot_aml, sizeof(slot_aml), &slot))
        return WLAN_ACPI_MAC_E_SLOT;
    if (!find_once(table, table_len, name_aml, sizeof(name_aml), &name))
        return WLAN_ACPI_MAC_E_NAME;

    for (size_t i = 0; i < WLAN_ACPI_MAC_LEN; i++)
        table[slot + 1 + 2 * i] = mac[i]; /* BytePrefix stays: 0x00 and 0x01 remain valid AML */
    table[name + 1] = '_';                 /* XDSD -> _DSD */

    table[ACPI_CHECKSUM_OFF] = 0;
    for (size_t i = 0; i < table_len; i++)
        sum = (uint8_t)(sum + table[i]);
    table[ACPI_CHECKSUM_OFF] = (uint8_t)(0u - sum);
    return WLAN_ACPI_MAC_OK;
}
