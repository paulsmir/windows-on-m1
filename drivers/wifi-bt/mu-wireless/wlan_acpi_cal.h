/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/*
 * The Wi-Fi transmit calibration from the platform.  Pure code shared by Mu's
 * AppleWirelessDataDxe (copied into the Mu tree) and the host test (tests/test_mu_wlan_cal.py).
 * No firmware types, no I/O, no printing.
 *
 * The blob (/arm-io/wlan wifi-calibration-msf) differs in size per machine, so it cannot be a
 * fixed slot in the template.  wlan_acpi_cal_build() writes a complete, data-only SSDT:
 *   Scope (\_SB.PCI1.RP00.WLAN) { Method (WCAL, 0) { Return (Buffer (n) { ... }) } }
 * Without a blob no table is built and the method does not exist.
 */
#ifndef WLAN_ACPI_CAL_H
#define WLAN_ACPI_CAL_H

#include <stddef.h>
#include <stdint.h>

#define WLAN_ACPI_CAL_MAX      8192u /* the driver's bound for the same blob */
#define WLAN_ACPI_CAL_OVERHEAD 76u   /* table length = this + blob length */

/* 0 when the blob is absent or larger than WLAN_ACPI_CAL_MAX */
size_t wlan_acpi_cal_table_len(size_t cal_len);

/* 0 = built.  out_len must be exactly wlan_acpi_cal_table_len(cal_len); on -1 nothing is written. */
int wlan_acpi_cal_build(uint8_t *out, size_t out_len, const uint8_t *cal, size_t cal_len);

#endif
