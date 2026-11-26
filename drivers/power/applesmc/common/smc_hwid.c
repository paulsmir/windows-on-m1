/* SPDX-License-Identifier: MIT */
#include "smc_hwid.h"

/* The three forms Windows lists for the ACPI _HID APPL0009 (EXP2941: VEN/DEV form first). */
static const char *const sensor_ids[] = { "ACPI\\VEN_APPL&DEV_0009", "ACPI\\APPL0009", "*APPL0009" };

static smc_u16 lower(smc_u16 c)
{
    return (c >= 'A' && c <= 'Z') ? (smc_u16)(c + ('a' - 'A')) : c;
}

/* s[0..len) equals the ASCII id, case-insensitively. */
static int eq(const smc_u16 *s, smc_u32 len, const char *id)
{
    smc_u32 i;
    for (i = 0; i < len; i++)
        if (!id[i] || lower(s[i]) != lower((smc_u16)(unsigned char)id[i]))
            return 0;
    return id[len] == 0;
}

int smc_hwid_is_sensor(const smc_u16 *m, smc_u32 n)
{
    smc_u32 start = 0, i, k;
    if (!m)
        return 0;
    for (i = 0; i < n; i++) {
        if (m[i] != 0)
            continue;
        if (i == start)
            return 0; /* empty string: end of the MULTI_SZ */
        for (k = 0; k < sizeof(sensor_ids) / sizeof(sensor_ids[0]); k++)
            if (eq(m + start, i - start, sensor_ids[k]))
                return 1;
        start = i + 1;
    }
    return 0; /* unterminated tail is never a match */
}
