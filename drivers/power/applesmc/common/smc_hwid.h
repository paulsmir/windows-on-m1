/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_HWID_H
#define APPLE_SMC_HWID_H
/*
 * Role selection from the device's hardware-ID list (DevicePropertyHardwareID, a UTF-16
 * MULTI_SZ). Windows lists an 8-character ACPI _HID in three forms, the VEN/DEV form FIRST:
 * "ACPI\VEN_APPL&DEV_0009", "ACPI\APPL0009", "*APPL0009" (EXP2941, guest). Every string is
 * checked; any of the three forms selects the role. Case-insensitive, bounds-checked: a string
 * without its terminating NUL inside `nchars` is never a match.
 */
#include "smc_proto.h"

/* 1 if any string of the MULTI_SZ names the thermal-sensor device (APPL0009) in any form. */
int smc_hwid_is_sensor(const smc_u16 *multisz, smc_u32 nchars);

#endif
