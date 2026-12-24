/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/* Wi-Fi calibration as a data-only SSDT; see wlan_acpi_cal.h. */
#include "wlan_acpi_cal.h"

#define HEADER_LEN 36u
#define CHECKSUM_OFF 9u

static const uint8_t header[HEADER_LEN] = {
    'S', 'S', 'D', 'T', 0, 0, 0, 0,          /* length: filled below */
    2, 0,                                    /* revision, checksum */
    'A', 'p', 'p', 'l', 'e', 0,
    'J', '3', '1', '3', 'W', 'C', 'A', 'L',
    1, 0, 0, 0, 'A', 'P', 'P', 'L', 1, 0, 0, 0,
};
/* \_SB.PCI1.RP00.WLAN: RootChar, MultiNamePrefix, 4 segments */
static const uint8_t scope_name[19] = {
    0x5C, 0x2F, 4, '_', 'S', 'B', '_', 'P', 'C', 'I', '1', 'R', 'P', '0', '0', 'W', 'L', 'A', 'N',
};

/* PkgLength in its three-byte form; the value counts these three bytes too */
static uint8_t *pkg_length(uint8_t *p, size_t n)
{
    p[0] = (uint8_t)(0x80u | (n & 0xFu));
    p[1] = (uint8_t)((n >> 4) & 0xFFu);
    p[2] = (uint8_t)((n >> 12) & 0xFFu);
    return p + 3;
}

static uint8_t *put(uint8_t *p, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; i++)
        p[i] = src[i];
    return p + n;
}

size_t wlan_acpi_cal_table_len(size_t cal_len)
{
    return cal_len && cal_len <= WLAN_ACPI_CAL_MAX ? cal_len + WLAN_ACPI_CAL_OVERHEAD : 0;
}

int wlan_acpi_cal_build(uint8_t *out, size_t out_len, const uint8_t *cal, size_t cal_len)
{
    static const uint8_t wcal[5] = {'W', 'C', 'A', 'L', 0}; /* NameSeg, MethodFlags: no arguments */
    const size_t buffer = 3u + 3u + cal_len;                /* PkgLength, WordConst, bytes */
    const size_t method = 3u + sizeof(wcal) + 1u + 1u + buffer; /* ..., ReturnOp, BufferOp */
    const size_t scope = 3u + sizeof(scope_name) + 1u + method; /* ..., MethodOp */
    uint8_t *p = out;
    uint8_t sum = 0;

    if (!out || !cal || !wlan_acpi_cal_table_len(cal_len) || out_len != wlan_acpi_cal_table_len(cal_len))
        return -1;
    p = put(p, header, sizeof(header));
    for (unsigned i = 0; i < 4u; i++)
        out[4 + i] = (uint8_t)(out_len >> (8u * i));
    *p++ = 0x10; /* ScopeOp */
    p = put(pkg_length(p, scope), scope_name, sizeof(scope_name));
    *p++ = 0x14; /* MethodOp */
    p = put(pkg_length(p, method), wcal, sizeof(wcal));
    *p++ = 0xA4; /* ReturnOp */
    *p++ = 0x11; /* BufferOp */
    p = pkg_length(p, buffer);
    *p++ = 0x0B; /* WordPrefix */
    *p++ = (uint8_t)(cal_len & 0xFFu);
    *p++ = (uint8_t)(cal_len >> 8);
    p = put(p, cal, cal_len);
    if ((size_t)(p - out) != out_len)
        return -1;
    for (size_t i = 0; i < out_len; i++)
        sum = (uint8_t)(sum + out[i]);
    out[CHECKSUM_OFF] = (uint8_t)(0u - sum);
    return 0;
}
