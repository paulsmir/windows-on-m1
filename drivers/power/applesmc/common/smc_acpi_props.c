/* SPDX-License-Identifier: MIT */
#include "smc_acpi_props.h"

#define ARG_HDR 4u
#define MAX_DEPTH 6

struct arg {
    smc_u32 type, len;
    const smc_u8 *data;
};

static int arg_at(const smc_u8 *p, smc_u32 left, struct arg *a)
{
    if (left < ARG_HDR)
        return -1;
    a->type = (smc_u32)p[0] | ((smc_u32)p[1] << 8);
    a->len = (smc_u32)p[2] | ((smc_u32)p[3] << 8);
    if (a->len > left - ARG_HDR)
        return -1;
    a->data = p + ARG_HDR;
    return 0;
}

static int str_eq(const struct arg *a, const char *name)
{
    smc_u32 i;
    if (a->type != SMC_ACPI_ARG_STRING || a->len == 0 || a->data[a->len - 1] != 0)
        return 0;
    for (i = 0; i < a->len; i++) {
        if ((char)a->data[i] != name[i])
            return 0;
        if (!name[i])
            return 1;
    }
    return 0;
}

/* Finds the value argument of {STRING name, value} anywhere in `count` arguments. */
static int find(const smc_u8 *p, smc_u32 len, smc_u32 count, const char *name, struct arg *val,
                int depth)
{
    smc_u32 off = 0, i;
    if (depth > MAX_DEPTH)
        return -1;
    for (i = 0; i < count && off < len; i++) {
        struct arg a;
        if (arg_at(p + off, len - off, &a))
            return -1;
        if (a.type == SMC_ACPI_ARG_PACKAGE) {
            struct arg k, v;
            /* a two-element package whose first element is the name? */
            if (!arg_at(a.data, a.len, &k) && str_eq(&k, name) &&
                !arg_at(a.data + ARG_HDR + k.len, a.len - ARG_HDR - k.len, &v) &&
                ARG_HDR + k.len + ARG_HDR + v.len == a.len) {
                *val = v;
                return 0;
            }
            if (!find(a.data, a.len, 0xffffffffu, name, val, depth + 1))
                return 0;
        }
        off += ARG_HDR + a.len;
    }
    return -1;
}

int smc_acpi_prop_u32(const smc_u8 *args, smc_u32 len, smc_u32 count, const char *name,
                      smc_u32 *out)
{
    struct arg v;
    if (find(args, len, count, name, &v, 0) || v.type != SMC_ACPI_ARG_INTEGER || v.len < 4)
        return -1;
    *out = (smc_u32)v.data[0] | ((smc_u32)v.data[1] << 8) | ((smc_u32)v.data[2] << 16) |
           ((smc_u32)v.data[3] << 24);
    return 0;
}

int smc_acpi_prop_str(const smc_u8 *args, smc_u32 len, smc_u32 count, const char *name, char *out,
                      smc_u32 cap)
{
    struct arg v;
    smc_u32 i;
    if (!cap || find(args, len, count, name, &v, 0) || v.type != SMC_ACPI_ARG_STRING ||
        v.len == 0 || v.data[v.len - 1] != 0)
        return -1;
    for (i = 0; i + 1 < cap && i + 1 < v.len; i++)
        out[i] = (char)v.data[i];
    out[i] = 0;
    return 0;
}
