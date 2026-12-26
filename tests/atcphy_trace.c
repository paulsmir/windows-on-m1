/* SPDX-License-Identifier: MIT */
/*
 * Prints every register access of the PHY code: all pairs of modes, both
 * orientations, all link rates, and the same again with one handshake after the
 * other that never answers.  Built with the original in m1n1 (ORIGINAL) and with
 * the port; the two outputs must be equal.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atcphy.h"

#define BLOCK 0x100000u
#define BASE(n) (((u64)(n) + 1u) << 28)
enum { CORE, AXI2AF, USB2PHY, PIPE, LPDPTX, BLOCKS };

static u32 value[BLOCKS][0x30000 / 4];
static FILE *out; /* not stdout: the original prints messages there */
static int stuck = -1; /* which handshake does not answer */

static u32 *cell(u64 address)
{
    unsigned block = (unsigned)(address >> 28) - 1u;
    u64 offset = address & 0xfffffff;

    if (block >= BLOCKS || offset >= sizeof(value[0]) || offset % 4) {
        fprintf(stderr, "BAD %llx\n", (unsigned long long)address);
        exit(1);
    }
    return &value[block][offset / 4];
}

static u32 read_model(u64 address)
{
    static const struct {
        u64 address, source;
        u32 mask;
    } copy[] = {
        {BASE(PIPE) + 0x14, BASE(PIPE) + 0x10, 1},          /* lock */
        {BASE(CORE) + 0x20004, BASE(CORE) + 0x20000, ~0u},  /* power */
    };
    static const struct {
        u64 address;
        u32 set, clear;
    } fixed[] = {
        {BASE(CORE) + 0x0a74, 1, 0},
        {BASE(CORE) + 0x7044, 1u << 3, 0},
        {BASE(CORE) + 0x9c, 1, 1u << 23},
        {BASE(CORE) + 0x804, 1, 0},
    };
    u32 v = *cell(address);
    int n = 0;

    for (size_t i = 0; i < sizeof(copy) / sizeof(copy[0]); i++, n++)
        if (copy[i].address == address)
            return stuck == n ? ~*cell(copy[i].source) & copy[i].mask
                              : *cell(copy[i].source) & copy[i].mask;
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++, n++)
        if (fixed[i].address == address)
            return stuck == n ? (v & ~fixed[i].set) | fixed[i].clear
                              : (v & ~fixed[i].clear) | fixed[i].set;
    if (address == BASE(CORE) + 0x2000) /* the APB command's acknowledge */
        return stuck == n ? v & ~2u : (v & ~2u) | (v & 1u) << 1;
    return v;
}
#define HANDSHAKES 7

static u32 do_read(u64 address)
{
    u32 v = read_model(address);

    fprintf(out, "R %llx %x\n", (unsigned long long)address, v);
    return v;
}
static void do_write(u64 address, u32 v)
{
    fprintf(out, "W %llx %x\n", (unsigned long long)address, v);
    *cell(address) = v;
}
static void do_delay(u32 us) { fprintf(out, "D %u\n", us); }

#ifdef ORIGINAL
u32 atcphy_test_read32(u64 a) { return do_read(a); }
void atcphy_test_write32(u64 a, u32 v) { do_write(a, v); }
void atcphy_test_udelay(u32 us) { do_delay(us); }
#else
#include "atcphy_compat.h"
u32 atcphy_read32(const volatile u8 *a) { return do_read((u64)(uintptr_t)a); }
void atcphy_write32(volatile u8 *a, u32 v) { do_write((u64)(uintptr_t)a, v); }
void atcphy_delay(u32 us) { do_delay(us); }
void *atcphy_allocate(size_t size) { return calloc(1, size); }
void atcphy_free(void *memory) { free(memory); }
void atcphy_log(const char *format, ...) { (void)format; }
#endif

#define SAY(...) fprintf(out, "# " __VA_ARGS__)

static void fill(void)
{
    u32 x = 0x12345678;

    for (size_t b = 0; b < BLOCKS; b++)
        for (size_t i = 0; i < sizeof(value[0]) / 4; i++) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            value[b][i] = x;
        }
}

int main(int argc, char **argv)
{
    static const struct atcphy_regs regs = {BASE(CORE), BASE(AXI2AF), BASE(USB2PHY),
                                            BASE(PIPE), BASE(LPDPTX)};
    static struct atcphy_tunable_entry e[9][2];
    static struct atcphy_tunables t;
    struct atcphy_tunable_set *sets[] = {
        &t.axi2af,     &t.common_a,   &t.common_b,   &t.lane_usb3[0], &t.lane_usb3[1],
        &t.lane_dp[0], &t.lane_dp[1], &t.lane_usb4[0], &t.lane_usb4[1]};
    static const u32 rates[] = {0, 1620, 2700, 5400, 8100, 1234};

    if (argc != 2 || !(out = fopen(argv[1], "w")))
        return 2;
    for (u32 i = 0; i < 9; i++) {
        e[i][0] = (struct atcphy_tunable_entry){0x15000 + i * 16, 0xff00ff, 0x110022 + i};
        e[i][1] = (struct atcphy_tunable_entry){0x15004 + i * 16, 0xffffffff, 0x33445566 + i};
        sets[i]->entries = e[i];
        sets[i]->count = 2;
    }
    for (stuck = -1; stuck < HANDSHAKES; stuck++)
        for (int from = 0; from <= (int)ATCPHY_MODE_DP; from++)
            for (int to = 0; to <= (int)ATCPHY_MODE_DP; to++)
                for (int flip = 0; flip < 2; flip++) {
                    atcphy_dev_t *phy;

                    fill();
                    SAY("stuck %d mode %d to %d flip %d\n", stuck, from, to, flip);
                    phy = atcphy_create("phy", "atc-phy,t8103", &regs, &t);
                    if (!phy)
                        return 1;
                    atcphy_reset_to_off(phy);
                    for (int k = 0; k < 2; k++) {
                        atcphy_mode_t mode = (atcphy_mode_t)(k ? to : from);

                        SAY("set %d\n", atcphy_set_mode(phy, mode, flip != 0));
                        SAY("host %d\n", atcphy_usb2_set_mode(phy, true));
                        atcphy_dwc3_reset_deassert(phy);
                        SAY("usb3 %d\n", atcphy_usb3_set_mode(phy, true));
                        SAY("busy %d\n", atcphy_set_mode(phy, ATCPHY_MODE_USB2, false));
                        SAY("lanes %u\n", atcphy_dp_lanes(phy));
                        for (size_t r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
                            SAY("rate %u %d\n", rates[r],
                                atcphy_dp_set_link_rate(phy, rates[r]));
                        atcphy_dwc3_reset_assert(phy);
                        SAY("down %d\n", atcphy_usb3_power_off(phy));
                        SAY("host %d\n", atcphy_usb2_set_mode(phy, false));
                        SAY("mode %d\n", (int)atcphy_get_mode(phy));
                    }
                    atcphy_destroy(phy);
                }
    return fclose(out) != 0;
}
