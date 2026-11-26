/* SPDX-License-Identifier: MIT */
/* Host tests for the thermal-zone sensor logic (PWR11). */
#include <stdio.h>
#include "../smc_thermal.h"

static int failures;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

static void test_conversion(void)
{
    CHECK(smc_thermal_mc_to_dk(0, 0) == 2732);          /* 273.15 K -> 2731.5 -> 2732 */
    CHECK(smc_thermal_mc_to_dk(110000, 0) == 3832);     /* 383.15 K */
    CHECK(smc_thermal_mc_to_dk(125000, 0) == 3982);
    CHECK(smc_thermal_mc_to_dk(150000, 0) == 4232);
    CHECK(smc_thermal_mc_to_dk(-40000, 0) == 2332);
    CHECK(smc_thermal_mc_to_dk(45000, 0) == 3182);
    CHECK(smc_thermal_mc_to_dk(36849, 0) == 3100);      /* 309.999 K -> 3099.99 -> 3100 */
    CHECK(smc_thermal_mc_to_dk(36800, 0) == 3100);      /* 309.95 K -> 3099.5 -> 3100 */
    CHECK(smc_thermal_mc_to_dk(36799, 0) == 3099);      /* 309.949 K */
    CHECK(smc_thermal_mc_to_dk(127000, 17000) == 3832); /* margin applied once */
    CHECK(smc_thermal_mc_to_dk(-300000, 0) == 0);       /* below 0 K */
    CHECK(smc_thermal_mc_to_dk(-273150, 0) == 0);
}

static void test_validity(void)
{
    CHECK(smc_thermal_valid_mc(-40000));
    CHECK(smc_thermal_valid_mc(150000));
    CHECK(!smc_thermal_valid_mc(-40001));
    CHECK(!smc_thermal_valid_mc(150001));
    CHECK(smc_thermal_valid_mc(0));
}

static void test_cfg_check(void)
{
    struct smc_thermal_cfg c = { 0, 3852, 0, 0, 0 };
    CHECK(smc_thermal_cfg_check(&c) == 0 && c.failsafe_after == 1 && c.crt_debounce == 0);
    c.crt_dk = 3982;
    CHECK(smc_thermal_cfg_check(&c) == 0 && c.crt_debounce == 1);
    c.crt_dk = 3852;
    CHECK(smc_thermal_cfg_check(&c) == -1); /* crt must lie above the fail-safe value */
    c.crt_dk = 0;
    c.failsafe_dk = 0;
    CHECK(smc_thermal_cfg_check(&c) == -1);
}

static struct smc_thermal_cfg cfg5(void)
{
    struct smc_thermal_cfg c = { 0, 3852, 5, 0, 0 };
    smc_thermal_cfg_check(&c);
    return c;
}

static void test_startup_and_failsafe(void)
{
    struct smc_thermal_cfg c = cfg5();
    struct smc_thermal_state s;
    int i;
    smc_thermal_init(&s, &c);
    /* Startup: fail-safe value, not counted as an event. */
    CHECK(s.reported_dk == 3852 && s.failsafe && !s.have_valid && s.failsafe_entries == 0);
    smc_thermal_tick(&s, &c, 0, 0);
    CHECK(s.reported_dk == 3852 && s.failsafe_entries == 0 && s.failsafe_ticks == 0);
    smc_thermal_tick(&s, &c, 1, 60000);
    CHECK(s.reported_dk == 3332 && !s.failsafe && s.have_valid && s.valid == 1);
    /* 4 misses: last valid value still reported. */
    for (i = 0; i < 4; i++)
        smc_thermal_tick(&s, &c, 0, 0);
    CHECK(s.reported_dk == 3332 && !s.failsafe && s.failsafe_entries == 0);
    /* 5th miss: fail-safe, counted once. */
    smc_thermal_tick(&s, &c, 0, 0);
    CHECK(s.reported_dk == 3852 && s.failsafe && s.failsafe_entries == 1 && s.failsafe_ticks == 1);
    smc_thermal_tick(&s, &c, 1, 999999); /* out of range: invalid, stays fail-safe */
    CHECK(s.reported_dk == 3852 && s.failsafe && s.failsafe_entries == 1 && s.failsafe_ticks == 2);
    CHECK(s.invalid == 7);
    /* One valid reading returns to normal (no latch). */
    smc_thermal_tick(&s, &c, 1, 70000);
    CHECK(s.reported_dk == 3432 && !s.failsafe && s.missed == 0 && s.last_valid_dk == 3432);
    /* A second outage counts a second entry. */
    for (i = 0; i < 5; i++)
        smc_thermal_tick(&s, &c, 0, 0);
    CHECK(s.failsafe && s.failsafe_entries == 2);
    CHECK(s.ticks == 1 + 1 + 4 + 1 + 1 + 1 + 5);
}

static void test_failsafe_after_one(void)
{
    struct smc_thermal_cfg c = { 0, 3852, 1, 0, 0 };
    struct smc_thermal_state s;
    smc_thermal_cfg_check(&c);
    smc_thermal_init(&s, &c);
    smc_thermal_tick(&s, &c, 1, 50000);
    smc_thermal_tick(&s, &c, 0, 0);
    CHECK(s.failsafe && s.failsafe_entries == 1);
}

static void test_crt_debounce(void)
{
    struct smc_thermal_cfg c = { 0, 3852, 5, 3982, 3 };
    struct smc_thermal_state s;
    smc_thermal_cfg_check(&c);
    smc_thermal_init(&s, &c);
    smc_thermal_tick(&s, &c, 1, 126000);
    CHECK(s.reported_dk == 3981 && s.crt_suppressed == 1);
    smc_thermal_tick(&s, &c, 1, 127000);
    CHECK(s.reported_dk == 3981 && s.crt_suppressed == 2);
    smc_thermal_tick(&s, &c, 1, 127000);
    CHECK(s.reported_dk == 4002); /* 3rd consecutive valid reading: reported */
    /* An invalid reading resets the count. */
    smc_thermal_tick(&s, &c, 0, 0);
    smc_thermal_tick(&s, &c, 1, 126000);
    CHECK(s.reported_dk == 3981);
    /* A reading below CRT resets it too. */
    smc_thermal_tick(&s, &c, 1, 126000);
    smc_thermal_tick(&s, &c, 1, 100000);
    CHECK(s.reported_dk == 3732 && s.crt_count == 0);
    smc_thermal_tick(&s, &c, 1, 126000);
    CHECK(s.reported_dk == 3981);
    /* crt_dk 0: no debounce at all. */
    {
        struct smc_thermal_cfg n = cfg5();
        smc_thermal_init(&s, &n);
        smc_thermal_tick(&s, &n, 1, 140000);
        CHECK(s.reported_dk == 4132 && s.crt_suppressed == 0);
    }
}

static void test_wait(void)
{
    CHECK(!smc_thermal_wait_satisfied(3000, 3000, 3100)); /* equal to low: not satisfied */
    CHECK(smc_thermal_wait_satisfied(2999, 3000, 3100));
    CHECK(!smc_thermal_wait_satisfied(3100, 3000, 3100));
    CHECK(smc_thermal_wait_satisfied(3101, 3000, 3100));
    CHECK(!smc_thermal_wait_satisfied(3050, 3000, 3100));
    CHECK(smc_thermal_wait_satisfied(3050, 0, 0));        /* any temperature is above 0 */
    CHECK(smc_thermal_wait_expired(0, 0));
    CHECK(!smc_thermal_wait_expired(SMC_THERMAL_WAIT_FOREVER, 0xffffffffffull));
    CHECK(!smc_thermal_wait_expired(1000, 999));
    CHECK(smc_thermal_wait_expired(1000, 1000));
}

int main(void)
{
    test_conversion();
    test_validity();
    test_cfg_check();
    test_startup_and_failsafe();
    test_failsafe_after_one();
    test_crt_debounce();
    test_wait();
    if (failures) {
        fprintf(stderr, "test_smc_thermal: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_smc_thermal: OK\n");
    return 0;
}
