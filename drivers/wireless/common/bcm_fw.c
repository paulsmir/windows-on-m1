/* SPDX-License-Identifier: MIT */
#include "bcm_fw.h"

#include <string.h>

/* ---- small character classes (no locale dependency) ---------------------------- */

static int is_lower(char c) { return c >= 'a' && c <= 'z'; }
static int is_upper(char c) { return c >= 'A' && c <= 'Z'; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alnum(char c) { return is_lower(c) || is_upper(c) || is_digit(c); }

typedef int (*char_class)(char c);

static int cls_board(char c) { return is_lower(c) || is_digit(c); }
static int cls_antenna(char c) { return is_upper(c) || is_digit(c); }
static int cls_alnum(char c) { return is_alnum(c); }
static int cls_lower(char c) { return is_lower(c); }
static int cls_upper(char c) { return is_upper(c); }
static int cls_digit(char c) { return is_digit(c); }

/* Cursor over a NUL-terminated name. */
typedef struct cursor {
    const char *p;
} cursor;

static int take_literal(cursor *c, const char *lit)
{
    size_t n = strlen(lit);
    if (strncmp(c->p, lit, n) != 0)
        return -1;
    c->p += n;
    return 0;
}

/* Copies a maximal non-empty run of class characters into dst. */
static int take_run(cursor *c, char_class cls, char *dst)
{
    size_t n = 0;
    while (c->p[n] && cls(c->p[n])) {
        if (n + 1 >= BCM_FW_NAME_MAX)
            return -1;
        n++;
    }
    if (n == 0)
        return -1;
    memcpy(dst, c->p, n);
    dst[n] = '\0';
    c->p += n;
    return 0;
}

/* Dotted decimal: digits ('.' digits)*. */
static int take_version(cursor *c, char *dst)
{
    size_t n = 0;
    int need_digit = 1;
    for (;;) {
        char ch = c->p[n];
        if (is_digit(ch)) {
            need_digit = 0;
        } else if (ch == '.' && !need_digit && is_digit(c->p[n + 1])) {
            need_digit = 1;
        } else {
            break;
        }
        if (n + 1 >= BCM_FW_NAME_MAX)
            return -1;
        n++;
    }
    if (n == 0 || need_digit)
        return -1;
    memcpy(dst, c->p, n);
    dst[n] = '\0';
    c->p += n;
    return 0;
}

static void fold_lower(char *s)
{
    for (; *s; s++)
        if (is_upper(*s))
            *s = (char)(*s - 'A' + 'a');
}

static int parse_nvram(const char *name, bcm_fw_name *out)
{
    cursor c = {name};
    if (take_literal(&c, "P-") || take_run(&c, cls_board, out->board))
        return -1;
    if (*c.p == '-') {
        c.p++;
        if (take_run(&c, cls_antenna, out->antenna))
            return -1;
    }
    if (take_literal(&c, "_M-") || take_run(&c, cls_alnum, out->module) ||
        take_literal(&c, "_V-") || take_run(&c, cls_lower, out->vendor) ||
        take_literal(&c, "__m-") || take_version(&c, out->version) ||
        take_literal(&c, ".txt") || *c.p != '\0')
        return -1;
    out->kind = BCM_FW_KIND_WLAN_NVRAM;
    return 0;
}

static int parse_blob(const char *name, bcm_fw_name *out)
{
    cursor c = {name};
    if (take_run(&c, cls_board, out->board))
        return -1;
    if (*c.p == '-') {
        c.p++;
        if (take_run(&c, cls_antenna, out->antenna))
            return -1;
    }
    if (strcmp(c.p, ".trx") == 0)
        out->kind = BCM_FW_KIND_WLAN_FIRMWARE;
    else if (strcmp(c.p, ".clmb") == 0)
        out->kind = BCM_FW_KIND_WLAN_CLM;
    else if (strcmp(c.p, ".txcb") == 0)
        out->kind = BCM_FW_KIND_WLAN_TXCAP;
    else
        return -1;
    return 0;
}

static int parse_bt(const char *name, bcm_fw_name *out)
{
    cursor c = {name};
    if (take_literal(&c, "BCM") || take_run(&c, cls_digit, out->chip) ||
        strlen(out->chip) != 4)
        return -1;
    if (!is_upper(c.p[0]) || !is_digit(c.p[1]))
        return -1;
    out->chiprev[0] = c.p[0];
    out->chiprev[1] = c.p[1];
    out->chiprev[2] = '\0';
    c.p += 2;
    if (take_literal(&c, "_") || take_version(&c, out->version) ||
        take_literal(&c, "_PCIE_macOS_") || take_run(&c, cls_alnum, out->board) ||
        take_literal(&c, "_OS_") || take_run(&c, cls_upper, out->vendor) ||
        take_literal(&c, "_") || take_run(&c, cls_digit, out->date) ||
        strlen(out->date) != 8 || take_literal(&c, ".bin") || *c.p != '\0')
        return -1;
    fold_lower(out->board);
    out->kind = BCM_FW_KIND_BT_FIRMWARE;
    return 0;
}

int bcm_fw_parse_name(const char *name, bcm_fw_name *out)
{
    if (!name || !out)
        return -1;
    memset(out, 0, sizeof(*out));
    if (name[0] == 'P' && name[1] == '-' && parse_nvram(name, out) == 0)
        return 0;
    memset(out, 0, sizeof(*out));
    if (strncmp(name, "BCM", 3) == 0 && parse_bt(name, out) == 0)
        return 0;
    memset(out, 0, sizeof(*out));
    if (parse_blob(name, out) == 0)
        return 0;
    memset(out, 0, sizeof(*out));
    return -1;
}

/* ---- selection ----------------------------------------------------------------- */

static int str_eq(const char *a, const char *b)
{
    return strcmp(a ? a : "", b ? b : "") == 0;
}

static int nonempty(const char *s) { return s && s[0]; }

int bcm_fw_select_wlan(const char *const *names, size_t count, bcm_fw_kind kind,
                       const bcm_wlan_identity *id)
{
    int pass;

    if (!names || !id || !nonempty(id->board))
        return -1;
    if (kind != BCM_FW_KIND_WLAN_FIRMWARE && kind != BCM_FW_KIND_WLAN_CLM &&
        kind != BCM_FW_KIND_WLAN_TXCAP && kind != BCM_FW_KIND_WLAN_NVRAM)
        return -1;
    if (kind == BCM_FW_KIND_WLAN_NVRAM &&
        (!nonempty(id->module) || !nonempty(id->vendor) || !nonempty(id->version)))
        return -1;

    /* pass 0: antenna-specific (only if an antenna is known); pass 1: generic. */
    for (pass = nonempty(id->antenna) ? 0 : 1; pass < 2; pass++) {
        const char *want_ant = pass == 0 ? id->antenna : "";
        size_t i;
        for (i = 0; i < count; i++) {
            bcm_fw_name n;
            if (!names[i] || bcm_fw_parse_name(names[i], &n) || n.kind != kind)
                continue;
            if (!str_eq(n.board, id->board) || !str_eq(n.antenna, want_ant))
                continue;
            if (kind == BCM_FW_KIND_WLAN_NVRAM &&
                (!str_eq(n.module, id->module) || !str_eq(n.vendor, id->vendor) ||
                 !str_eq(n.version, id->version)))
                continue;
            return (int)i;
        }
    }
    return -1;
}

int bcm_fw_version_cmp(const char *a, const char *b)
{
    while (*a || *b) {
        unsigned long va = 0, vb = 0;
        while (is_digit(*a))
            va = va * 10u + (unsigned long)(*a++ - '0');
        while (is_digit(*b))
            vb = vb * 10u + (unsigned long)(*b++ - '0');
        if (va != vb)
            return va < vb ? -1 : 1;
        if (*a == '.')
            a++;
        if (*b == '.')
            b++;
        if (!*a && *b)
            return -1;
        if (*a && !*b)
            return 1;
    }
    return 0;
}

const char *bcm_bt_vendor_from_otp(const char *otp_vendor)
{
    if (str_eq(otp_vendor, "m"))
        return "MUR";
    if (str_eq(otp_vendor, "u"))
        return "USI";
    return NULL;
}

int bcm_fw_select_bt(const char *const *names, size_t count, const char *chip,
                     const char *chiprev, const char *board, const char *vendor)
{
    int best = -1;
    bcm_fw_name best_name;
    size_t i;

    if (!names || !nonempty(chip) || !nonempty(chiprev) || !nonempty(board) ||
        !nonempty(vendor))
        return -1;
    memset(&best_name, 0, sizeof(best_name));
    for (i = 0; i < count; i++) {
        bcm_fw_name n;
        if (!names[i] || bcm_fw_parse_name(names[i], &n) || n.kind != BCM_FW_KIND_BT_FIRMWARE)
            continue;
        if (!str_eq(n.chip, chip) || !str_eq(n.chiprev, chiprev) || !str_eq(n.board, board) ||
            !str_eq(n.vendor, vendor))
            continue;
        if (best >= 0) {
            int v = bcm_fw_version_cmp(n.version, best_name.version);
            if (v < 0 || (v == 0 && strcmp(n.date, best_name.date) <= 0))
                continue;
        }
        best = (int)i;
        best_name = n;
    }
    return best;
}

/* ---- NVRAM image ----------------------------------------------------------------- */

enum nv_state { NV_IDLE, NV_KEY, NV_VALUE, NV_COMMENT };

static int nv_char(char c)
{
    /* printable ASCII except the comment marker; ' ' allowed inside values */
    return c != '#' && (unsigned char)c >= 0x20 && (unsigned char)c < 0x7f;
}

static int nv_space(char c) { return c == ' ' || c == '\r' || c == '\n' || c == '\t'; }

static const char nv_default_boardrev[] = "boardrev=0xff";

size_t bcm_nvram_image_bound(size_t in_len)
{
    if (in_len > BCM_NVRAM_MAX)
        in_len = BCM_NVRAM_MAX;
    /* entries + final NUL for an unterminated last value + default boardrev + pad + token */
    return in_len + 1u + sizeof(nv_default_boardrev) + 3u + 4u;
}

/* Appends key[0..klen) followed by rest[0..rlen) and a NUL terminator. */
static int emit2(uint8_t *out, size_t cap, size_t *len, const char *key, size_t klen,
                 const char *rest, size_t rlen)
{
    size_t n = klen + rlen;
    /* entry + NUL must fit, and the image must stay inside the firmware limit */
    if (*len + n + 1u > cap || *len + n + 1u >= BCM_NVRAM_MAX)
        return -1;
    memcpy(out + *len, key, klen);
    memcpy(out + *len + klen, rest, rlen);
    *len += n;
    out[(*len)++] = 0;
    return 0;
}

static int emit(uint8_t *out, size_t cap, size_t *len, const char *src, size_t n)
{
    return emit2(out, cap, len, src, n, "", 0);
}

bcm_nvram_status bcm_nvram_build_image(const char *text, size_t text_len, uint8_t *out,
                                       size_t out_cap, size_t *out_len)
{
    enum nv_state st = NV_IDLE;
    size_t pos = 0, entry = 0, key_end = 0, eq = 0, len = 0, padded, words;
    int boardrev = 0;
    uint32_t token;

    if (!text || !out || !out_len)
        return BCM_NVRAM_BAD_ARG;
    *out_len = 0;

    while (pos < text_len) {
        char c = text[pos];
        switch (st) {
        case NV_IDLE:
            if (c == '\n' || c == '#') {
                st = NV_COMMENT;
            } else if (nv_space(c) || c == '\0') {
                pos++;
            } else if (nv_char(c)) {
                entry = pos;
                key_end = 0;
                st = NV_KEY;
            } else {
                pos++; /* invalid character: ignored */
            }
            break;
        case NV_KEY:
            if (c == ' ' || c == '\t') {
                /* Whitespace between key and '=' is stripped (asahi-installer
                 * process_nvram; real macOS shikoku NVRAM has "key =value").  Any other
                 * whitespace inside a key makes the line malformed, as in brcmfmac. */
                size_t j = pos;
                while (j < text_len && (text[j] == ' ' || text[j] == '\t'))
                    j++;
                if (j < text_len && text[j] == '=') {
                    key_end = pos;
                    pos = j;
                } else {
                    st = NV_COMMENT;
                }
                break;
            }
            if (c == '=') {
                size_t klen;
                if (key_end <= entry)
                    key_end = pos;
                klen = key_end - entry;
                if (klen >= 4 && strncmp(text + entry, "RAW1", 4) == 0) {
                    st = NV_COMMENT;
                } else {
                    st = NV_VALUE;
                    if ((klen >= 7 && strncmp(text + entry, "devpath", 7) == 0) ||
                        (klen >= 5 && strncmp(text + entry, "pcie/", 5) == 0))
                        return BCM_NVRAM_MULTI_DEVICE;
                    if (klen >= 8 && strncmp(text + entry, "boardrev", 8) == 0)
                        boardrev = 1;
                }
                eq = pos;
                pos++;
            } else if (!nv_char(c)) {
                st = NV_COMMENT; /* malformed key: skip the rest of the line */
            } else {
                pos++;
            }
            break;
        case NV_VALUE:
            if (!nv_char(c)) {
                if (emit2(out, out_cap, &len, text + entry, key_end - entry, text + eq,
                          pos - eq))
                    return BCM_NVRAM_TOO_LARGE;
                st = NV_IDLE;
            } else {
                pos++;
            }
            break;
        case NV_COMMENT:
            while (pos < text_len && text[pos] != '\n')
                pos++;
            if (pos < text_len)
                pos++;
            st = NV_IDLE;
            break;
        }
    }
    /* Deliberate difference from brcmfmac: a final value without a trailing newline is
     * kept instead of silently dropped. */
    if (st == NV_VALUE &&
        emit2(out, out_cap, &len, text + entry, key_end - entry, text + eq, pos - eq))
        return BCM_NVRAM_TOO_LARGE;

    if (len == 0)
        return BCM_NVRAM_EMPTY;
    if (!boardrev &&
        emit(out, out_cap, &len, nv_default_boardrev, sizeof(nv_default_boardrev) - 1u))
        return BCM_NVRAM_TOO_LARGE;

    padded = (len + 1u + 3u) & ~(size_t)3u;
    if (padded + 4u > out_cap)
        return BCM_NVRAM_TOO_LARGE;
    while (len < padded)
        out[len++] = 0;
    words = padded / 4u;
    token = ((~(uint32_t)words) << 16) | ((uint32_t)words & 0xffffu);
    out[len++] = (uint8_t)(token & 0xffu);
    out[len++] = (uint8_t)((token >> 8) & 0xffu);
    out[len++] = (uint8_t)((token >> 16) & 0xffu);
    out[len++] = (uint8_t)((token >> 24) & 0xffu);
    *out_len = len;
    return BCM_NVRAM_OK;
}
