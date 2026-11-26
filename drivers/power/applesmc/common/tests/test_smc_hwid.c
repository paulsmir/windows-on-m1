/* SPDX-License-Identifier: MIT */
/* Host tests for the hardware-ID role selection (PWR11; EXP2941 regression). */
#include <stdio.h>
#include <string.h>
#include "../smc_hwid.h"

static int failures;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

/* Builds a UTF-16 MULTI_SZ from NUL-separated ASCII, double-NUL terminated. */
static smc_u32 multisz(smc_u16 *out, smc_u32 cap, const char *const *ids, int n)
{
    smc_u32 k = 0;
    int i;
    for (i = 0; i < n; i++) {
        const char *s = ids[i];
        while (*s && k < cap)
            out[k++] = (smc_u16)(unsigned char)*s++;
        if (k < cap)
            out[k++] = 0;
    }
    if (k < cap)
        out[k++] = 0;
    return k;
}

static void test_real_order(void)
{
    /* EXP2941, guest Get-PnpDevice HardwareID of ACPI\APPL0009\0, in this order. */
    const char *sensor[] = { "ACPI\\VEN_APPL&DEV_0009", "ACPI\\APPL0009", "*APPL0009" };
    const char *smc[] = { "ACPI\\VEN_APPL&DEV_0008", "ACPI\\APPL0008", "*APPL0008" };
    smc_u16 b[128];
    smc_u32 n = multisz(b, 128, sensor, 3);
    CHECK(smc_hwid_is_sensor(b, n));
    n = multisz(b, 128, smc, 3);
    CHECK(!smc_hwid_is_sensor(b, n));
}

static void test_each_form_alone(void)
{
    const char *forms[] = { "ACPI\\VEN_APPL&DEV_0009", "ACPI\\APPL0009", "*APPL0009",
                            "acpi\\appl0009", "ACPI\\ven_appl&dev_0009" };
    smc_u16 b[64];
    int i;
    for (i = 0; i < 5; i++) {
        smc_u32 n = multisz(b, 64, &forms[i], 1);
        CHECK(smc_hwid_is_sensor(b, n));
    }
}

static void test_near_misses(void)
{
    const char *bad[] = { "ACPI\\APPL00090", "ACPI\\APPL000", "ACPI\\VEN_APPL&DEV_00090",
                          "APPL0009", "ACPI\\APPL0010", "*APPL00099", "" };
    smc_u16 b[64];
    int i;
    for (i = 0; i < 7; i++) {
        smc_u32 n = multisz(b, 64, &bad[i], 1);
        CHECK(!smc_hwid_is_sensor(b, n));
    }
}

static void test_malformed(void)
{
    smc_u16 b[16];
    smc_u32 i;
    const char *one[] = { "ACPI\\APPL0009" };
    smc_u32 n = multisz(b, 16, one, 1);
    CHECK(smc_hwid_is_sensor(b, n));
    for (i = 0; i < n - 2; i++) /* truncated before the terminating NUL: never a match */
        CHECK(!smc_hwid_is_sensor(b, i));
    CHECK(!smc_hwid_is_sensor(NULL, 0));
    for (i = 0; i < 16; i++) /* no terminator at all inside the buffer */
        b[i] = 'A';
    CHECK(!smc_hwid_is_sensor(b, 16));
}

static void test_role(void)
{
    const char *sensor[] = { "ACPI\\VEN_APPL&DEV_0009", "ACPI\\APPL0009", "*APPL0009" };
    const char *smc[] = { "ACPI\\VEN_APPL&DEV_0008", "ACPI\\APPL0008", "*APPL0008" };
    const char *other[] = { "ACPI\\VEN_APPL&DEV_0099", "ACPI\\APPL0099", "*APPL0099" };
    const char *both[] = { "ACPI\\APPL0008", "ACPI\\APPL0009" };
    const char *smc_only_star[] = { "*APPL0008" };
    smc_u16 hw[128], cid[64];
    smc_u32 n, m;
    n = multisz(hw, 128, sensor, 3);
    CHECK(smc_hwid_role(hw, n, NULL, 0) == SMC_ROLE_SENSOR);
    n = multisz(hw, 128, smc, 3);
    CHECK(smc_hwid_role(hw, n, NULL, 0) == SMC_ROLE_SMC);
    n = multisz(hw, 128, other, 3);
    CHECK(smc_hwid_role(hw, n, NULL, 0) == SMC_ROLE_NONE);   /* fail closed, never the SMC role */
    n = multisz(hw, 128, both, 2);
    CHECK(smc_hwid_role(hw, n, NULL, 0) == SMC_ROLE_NONE);   /* ambiguous: fail closed */
    CHECK(smc_hwid_role(NULL, 0, NULL, 0) == SMC_ROLE_NONE);
    /* compatible IDs decide only when the hardware IDs name neither role */
    n = multisz(hw, 128, other, 3);
    m = multisz(cid, 64, smc_only_star, 1);
    CHECK(smc_hwid_role(hw, n, cid, m) == SMC_ROLE_SMC);
    n = multisz(hw, 128, sensor, 3);
    CHECK(smc_hwid_role(hw, n, cid, m) == SMC_ROLE_SENSOR);  /* hardware IDs win */
}

int main(void)
{
    test_role();
    test_real_order();
    test_each_form_alone();
    test_near_misses();
    test_malformed();
    if (failures) {
        fprintf(stderr, "test_smc_hwid: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_smc_hwid: OK\n");
    return 0;
}
