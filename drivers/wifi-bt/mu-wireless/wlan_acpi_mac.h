/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/*
 * D17: the Wi-Fi MAC address from the platform.  Pure code shared by Mu's
 * AppleWirelessDataDxe (copied into the Mu tree) and the host test
 * (tests/test_mu_wlan_mac.py).  No firmware types, no I/O, no printing.
 *
 * The wireless SSDT (OEM table id "J313WPC1", generator variant g3-mac) carries
 *   Device (WLAN) { Name (_ADR, 0) Name (XDSD, Package () { UUID, Package () {
 *     Package () { "local-mac-address", Package () { 0xA5, 0x5A, 0xC3, 0x3C, 0x96, 0x69 } } } }) }
 * wlan_acpi_mac_patch() writes the six address bytes over the placeholders, renames
 * XDSD to _DSD and fixes the table checksum.  Without a valid address nothing is
 * written: the table keeps XDSD, i.e. the device has no _DSD at all.
 */
#ifndef WLAN_ACPI_MAC_H
#define WLAN_ACPI_MAC_H

#include <stddef.h>
#include <stdint.h>

#define WLAN_ACPI_MAC_LEN 6

enum wlan_acpi_mac_status {
    WLAN_ACPI_MAC_OK = 0,
    WLAN_ACPI_MAC_E_ADDRESS = -1,  /* not 6 bytes, multicast, or all-zero */
    WLAN_ACPI_MAC_E_TABLE = -2,    /* not an ACPI table of the stated length */
    WLAN_ACPI_MAC_E_SLOT = -3,     /* placeholder bytes not found exactly once */
    WLAN_ACPI_MAC_E_NAME = -4,     /* XDSD name not found exactly once */
};

/* 6 bytes, unicast (I/G bit clear), not all-zero: the Wi-Fi driver's rule. */
int wlan_acpi_mac_valid(const uint8_t *mac, size_t len);

/* Patch a copy of the table in place.  On any error the table is left unchanged. */
int wlan_acpi_mac_patch(uint8_t *table, size_t table_len, const uint8_t *mac, size_t mac_len);

#endif
