/* SPDX-License-Identifier: MIT */
#include "smc_hwid.h"

/* The three forms Windows lists for an 8-character ACPI _HID (EXP2941: VEN/DEV form first). */
static const char *const sensor_ids[] = { "ACPI\\VEN_APPL&DEV_0009", "ACPI\\APPL0009", "*APPL0009" };
static const char *const smc_ids[] = { "ACPI\\VEN_APPL&DEV_0008", "ACPI\\APPL0008", "*APPL0008" };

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

static int any_of(const smc_u16 *m, smc_u32 n, const char *const *ids, smc_u32 nids)
{
    smc_u32 start = 0, i, k;
    if (!m)
        return 0;
    for (i = 0; i < n; i++) {
        if (m[i] != 0)
            continue;
        if (i == start)
            return 0; /* empty string: end of the MULTI_SZ */
        for (k = 0; k < nids; k++)
            if (eq(m + start, i - start, ids[k]))
                return 1;
        start = i + 1;
    }
    return 0; /* unterminated tail is never a match */
}

int smc_hwid_is_sensor(const smc_u16 *m, smc_u32 n)
{
    return any_of(m, n, sensor_ids, sizeof(sensor_ids) / sizeof(sensor_ids[0]));
}

int smc_hwid_is_smc(const smc_u16 *m, smc_u32 n)
{
    return any_of(m, n, smc_ids, sizeof(smc_ids) / sizeof(smc_ids[0]));
}

static enum smc_role decide(const smc_u16 *m, smc_u32 n)
{
    int sensor = smc_hwid_is_sensor(m, n), smc = smc_hwid_is_smc(m, n);
    if (sensor && !smc)
        return SMC_ROLE_SENSOR;
    if (smc && !sensor)
        return SMC_ROLE_SMC;
    return SMC_ROLE_NONE; /* neither, or both: undecidable */
}

enum smc_role smc_hwid_role(const smc_u16 *hwids, smc_u32 hw_nchars, const smc_u16 *compat,
                            smc_u32 compat_nchars)
{
    enum smc_role r = decide(hwids, hw_nchars);
    if (r != SMC_ROLE_NONE)
        return r;
    if (smc_hwid_is_sensor(hwids, hw_nchars) && smc_hwid_is_smc(hwids, hw_nchars))
        return SMC_ROLE_NONE; /* ambiguous hardware IDs are never resolved by compatible IDs */
    return decide(compat, compat_nchars);
}
