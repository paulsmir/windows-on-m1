/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_caps.c: the exact return parameters of a successful Command Complete
 * are kept; failures, short replies, out-of-range pages, Command Status and other opcodes
 * change nothing. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_caps.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static int cc(bcmbt_caps *c, uint16_t op, uint8_t status, const uint8_t *ret, uint8_t rlen)
{
    uint8_t e[80];
    e[0] = 0x0e; e[1] = (uint8_t)(4u + rlen); e[2] = 1; e[3] = (uint8_t)op; e[4] = (uint8_t)(op >> 8);
    e[5] = status;
    if (rlen)
        memcpy(e + 6, ret, rlen);
    return bcmbt_caps_event(c, e, 6u + rlen);
}

int main(void)
{
    bcmbt_caps c, z;
    uint8_t cmds[64], f[8], x[10];
    unsigned i;
    for (i = 0; i < 64; i++)
        cmds[i] = (uint8_t)(i * 7u + 1u);
    for (i = 0; i < 8; i++)
        f[i] = (uint8_t)(0xa0u + i);
    bcmbt_caps_init(&c);
    bcmbt_caps_init(&z);
    /* failures and short replies change nothing */
    CHECK(cc(&c, 0x1002, 0x01, cmds, 64) == 0);
    CHECK(cc(&c, 0x1002, 0, cmds, 63) == 0);
    CHECK(cc(&c, 0x1003, 0, f, 7) == 0);
    CHECK(cc(&c, 0x1001, 0, f, 8) == 0);
    {
        uint8_t cs[6] = { 0x0f, 4, 0, 1, 0x02, 0x10 };
        CHECK(bcmbt_caps_event(&c, cs, 6) == 0);
        cs[1] = 5;                                   /* lying length */
        CHECK(bcmbt_caps_event(&c, cs, 6) == 0);
    }
    CHECK(memcmp(&c, &z, sizeof(c)) == 0);
    /* successful replies are kept verbatim */
    CHECK(cc(&c, 0x1002, 0, cmds, 64) == 1);
    CHECK(c.have_commands && memcmp(c.commands, cmds, 64) == 0);
    CHECK(cc(&c, 0x1003, 0, f, 8) == 1 && c.have_features && memcmp(c.features, f, 8) == 0);
    CHECK(cc(&c, 0x2003, 0, f, 8) == 1 && c.have_le && memcmp(c.le_features, f, 8) == 0);
    x[0] = 1; x[1] = 2;
    memcpy(x + 2, f, 8);
    CHECK(cc(&c, 0x1004, 0, x, 10) == 1);
    CHECK(c.ext_valid == 0x02 && c.ext_max_page == 2 && memcmp(c.ext[1], f, 8) == 0);
    x[0] = 2; x[2] = 0x55;
    CHECK(cc(&c, 0x1004, 0, x, 10) == 1 && c.ext_valid == 0x06 && c.ext[2][0] == 0x55);
    x[0] = 4;                                        /* beyond the kept pages */
    CHECK(cc(&c, 0x1004, 0, x, 10) == 0 && c.ext_valid == 0x06);
    CHECK(cc(&c, 0x1004, 0, x, 9) == 0);
    CHECK(c.updates == 5);
    /* a later re-read overwrites */
    cmds[5] = 0;
    CHECK(cc(&c, 0x1002, 0, cmds, 64) == 1 && c.commands[5] == 0 && c.updates == 6);
    /* Read_BD_ADDR replies vs the address left at setup: counts only */
    {
        static const uint8_t a[6] = { 1, 2, 3, 4, 5, 6 }, b[6] = { 1, 2, 3, 4, 5, 7 };
        bcmbt_caps_init(&c);
        CHECK(cc(&c, 0x1009, 0, a, 6) == 0);                 /* bcmbt_caps_event ignores it */
        {
            uint8_t e[12] = { 0x0e, 10, 1, 0x09, 0x10, 0, 1, 2, 3, 4, 5, 6 };
            CHECK(bcmbt_caps_bdaddr_event(&c, a, e, 12) == 1 && c.bdaddr_same == 1);
            CHECK(bcmbt_caps_bdaddr_event(&c, b, e, 12) == 1 && c.bdaddr_diff == 1);
            CHECK(bcmbt_caps_bdaddr_event(&c, NULL, e, 12) == 1 && c.bdaddr_reads == 3);
            e[5] = 0x12;                                     /* failed read: not counted */
            CHECK(bcmbt_caps_bdaddr_event(&c, a, e, 12) == 0);
            e[5] = 0; e[1] = 9;                              /* short reply */
            CHECK(bcmbt_caps_bdaddr_event(&c, a, e, 11) == 0);
            e[1] = 10; e[3] = 0x01;                          /* other opcode */
            CHECK(bcmbt_caps_bdaddr_event(&c, a, e, 12) == 0);
        }
        CHECK(c.bdaddr_reads == 3 && c.bdaddr_same == 1 && c.bdaddr_diff == 1 && c.updates == 0);
    }
    /* buffer sizes: controller replies and the stack's Host_Buffer_Size (0.0.12.0) */
    {
        static const uint8_t rb[7] = { 0xfd, 0x03, 0x40, 0x08, 0x00, 0x01, 0x00 };   /* 1021, 8 */
        static const uint8_t lb[3] = { 0xfb, 0x00, 0x0f };                           /* 251, 15 */
        uint8_t hb[10] = { 0x33, 0x0c, 7, 0xfc, 0x03, 0xff, 0x14, 0x00, 0x00, 0x00 }; /* 1020, 20 */
        bcmbt_caps_init(&c);
        CHECK(cc(&c, 0x1005, 0, rb, 6) == 0 && cc(&c, 0x1005, 1, rb, 7) == 0 && !c.have_ctl_buf);
        CHECK(cc(&c, 0x1005, 0, rb, 7) == 1 && c.have_ctl_buf && c.ctl_acl_len == 1021 && c.ctl_acl_pkts == 8);
        CHECK(cc(&c, 0x2002, 0, lb, 2) == 0);
        CHECK(cc(&c, 0x2002, 0, lb, 3) == 1 && c.have_le_buf && c.le_acl_len == 251 && c.le_acl_pkts == 15);
        CHECK(bcmbt_caps_command(&c, hb, 9) == 0 && !c.have_host_buf);
        CHECK(bcmbt_caps_command(&c, hb, 10) == 1 && c.host_acl_len == 1020 && c.host_acl_pkts == 20);
        hb[0] = 0x31;
        CHECK(bcmbt_caps_command(&c, hb, 10) == 0);
    }
    printf("bcmbt_caps: all tests passed\n");
    return 0;
}
