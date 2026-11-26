/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_ACPI_PROPS_H
#define APPLE_SMC_ACPI_PROPS_H
/*
 * Device-property lookup in an evaluated ACPI _DSD (PWR11 sensor devices).
 *
 * Input: the argument area of an ACPI_EVAL_OUTPUT_BUFFER (V1) returned by IOCTL_ACPI_EVAL_METHOD
 * for "_DSD": `count` ACPI_METHOD_ARGUMENT records back to back, each {u16 Type, u16 DataLength,
 * Data[DataLength]}, a package's Data holding its elements the same way (acpiioct.h:
 * INTEGER 0, STRING 1, BUFFER 2, PACKAGE 3; integers are 4-byte).
 *
 * The lookup searches every nesting level for a 2-element package {STRING name, value}, so it
 * does not depend on how the evaluator flattens the outer _DSD package. Every length is checked
 * against the buffer; a malformed buffer finds nothing.
 */
#include "smc_proto.h"

#define SMC_ACPI_ARG_INTEGER 0u
#define SMC_ACPI_ARG_STRING 1u
#define SMC_ACPI_ARG_BUFFER 2u
#define SMC_ACPI_ARG_PACKAGE 3u

/* 0 and *out set if found as an integer; -1 otherwise. */
int smc_acpi_prop_u32(const smc_u8 *args, smc_u32 len, smc_u32 count, const char *name,
                      smc_u32 *out);
/* 0 and a NUL-terminated copy (truncated to cap - 1) if found as a string; -1 otherwise. */
int smc_acpi_prop_str(const smc_u8 *args, smc_u32 len, smc_u32 count, const char *name, char *out,
                      smc_u32 cap);

#endif
