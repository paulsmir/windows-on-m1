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

/*
 * Bluetooth names are '_'-separated tokens (asahi-installer bluetooth.py parse_fname):
 *   BCM<4 digits><A-Z><digit> _ <tag tokens...> _ PCIE [_ macOS] [_ Willamette] _ <Board>
 *   ... exactly one vendor token among AMKOR/MUR/USI/GEN ... [_ <8-digit date>] .bin|.ptb
 * Development firmware (any token starting with "DEV") is rejected.
 */
#define BT_MAX_TOKENS 24u
#define BT_NAME_MAX 160u

static int is_vendor_token(const char *t)
{
    return strcmp(t, "AMKOR") == 0 || strcmp(t, "MUR") == 0 || strcmp(t, "USI") == 0 ||
           strcmp(t, "GEN") == 0;
}

static int copy_field(char *dst, const char *src)
{
    size_t n = strlen(src);
    if (n >= BCM_FW_NAME_MAX)
        return -1;
    memcpy(dst, src, n + 1u);
    return 0;
}

static int parse_bt(const char *name, bcm_fw_name *out)
{
    char buf[BT_NAME_MAX];
    char *tok[BT_MAX_TOKENS];
    size_t len = strlen(name), ntok = 0, i, pcie = 0, board, vendor_at = 0, vendors = 0;
    char *p;

    if (len < 5u || len >= sizeof(buf))
        return -1;
    if (strcmp(name + len - 4u, ".bin") == 0)
        out->kind = BCM_FW_KIND_BT_FIRMWARE;
    else if (strcmp(name + len - 4u, ".ptb") == 0)
        out->kind = BCM_FW_KIND_BT_PATCH;
    else
        return -1;
    memcpy(buf, name, len - 4u);
    buf[len - 4u] = '\0';

    for (p = buf;;) {
        char *u = strchr(p, '_');
        if (ntok == BT_MAX_TOKENS)
            return -1;
        tok[ntok++] = p;
        if (!u)
            break;
        *u = '\0';
        p = u + 1;
    }

    /* token 0: BCM + 4 digits + stepping */
    if (strlen(tok[0]) != 9u || strncmp(tok[0], "BCM", 3) != 0)
        return -1;
#ifdef _MSC_VER
    /* C6385 false positives: strlen(tok[0]) == 9 is checked just above */
#pragma warning(push)
#pragma warning(disable : 6385)
#endif
    for (i = 3; i < 7; i++)
        if (!is_digit(tok[0][i]))
            return -1;
    if (!is_upper(tok[0][7]) || !is_digit(tok[0][8]))
        return -1;
    memcpy(out->chip, tok[0] + 3, 4);
#ifdef _MSC_VER
#pragma warning(pop)
#endif
    out->chip[4] = '\0';
    out->chiprev[0] = tok[0][7];
    out->chiprev[1] = tok[0][8];
    out->chiprev[2] = '\0';

    for (i = 1; i < ntok; i++) {
        if (strncmp(tok[i], "DEV", 3) == 0)
            return -1;
        if (!pcie && strcmp(tok[i], "PCIE") == 0)
            pcie = i;
    }
    if (!pcie)
        return -1;

    /* version/tag: tokens 1..pcie-1 joined with '_' */
    out->version[0] = '\0';
    for (i = 1; i < pcie; i++) {
        size_t have = strlen(out->version), add = strlen(tok[i]);
        if (have + add + 2u >= BCM_FW_NAME_MAX)
            return -1;
        if (i > 1)
            out->version[have++] = '_';
        memcpy(out->version + have, tok[i], add + 1u);
    }

    board = pcie + 1u;
    if (board < ntok && strcmp(tok[board], "macOS") == 0)
        board++;
    if (board < ntok && strcmp(tok[board], "Willamette") == 0)
        board++;
    if (board >= ntok || !tok[board][0])
        return -1;
    for (p = tok[board]; *p; p++)
        if (!is_alnum(*p))
            return -1;
    if (copy_field(out->board, tok[board]))
        return -1;
    len = strlen(out->board);
    if (len > 3u && strcmp(out->board + len - 3u, "ES2") == 0)
        out->board[len - 3u] = '\0';
    fold_lower(out->board);

    for (i = board + 1u; i < ntok; i++) {
        if (is_vendor_token(tok[i])) {
            vendors++;
            vendor_at = i;
        }
    }
    if (vendors != 1u || copy_field(out->vendor, tok[vendor_at]))
        return -1;

    if (ntok - 1u > vendor_at && strlen(tok[ntok - 1u]) == 8u) {
        int all = 1;
        for (p = tok[ntok - 1u]; *p; p++)
            all &= is_digit(*p);
        if (all && copy_field(out->date, tok[ntok - 1u]))
            return -1;
    }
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
        int da = is_digit(*a), db = is_digit(*b);
        if (da && db) {
            while (is_digit(*a))
                va = va * 10u + (unsigned long)(*a++ - '0');
            while (is_digit(*b))
                vb = vb * 10u + (unsigned long)(*b++ - '0');
            if (va != vb)
                return va < vb ? -1 : 1;
            continue;
        }
        /* every other position compares as one character, so the walk always advances */
        if (*a != *b)
            return (unsigned char)*a < (unsigned char)*b ? -1 : 1;
        a++;
        b++;
    }
    return 0;
}

const char *bcm_bt_vendor_from_otp(const char *otp_vendor)
{
    if (str_eq(otp_vendor, "a"))
        return "AMKOR";
    if (str_eq(otp_vendor, "m"))
        return "MUR";
    if (str_eq(otp_vendor, "u"))
        return "USI";
    return NULL;
}

static int is_dotted(const char *v)
{
    int need_digit = 1;
    if (!v || !*v)
        return 0;
    for (; *v; v++) {
        if (is_digit(*v))
            need_digit = 0;
        else if (*v == '.' && !need_digit)
            need_digit = 1;
        else
            return 0;
    }
    return !need_digit;
}

static int select_bt_vendor(const char *const *names, size_t count, bcm_fw_kind kind,
                            const char *chip, const char *chiprev, const char *board,
                            const char *vendor)
{
    int best = -1;
    size_t matches = 0, dotted = 0, i;
    bcm_fw_name best_name;

    memset(&best_name, 0, sizeof(best_name));
    for (i = 0; i < count; i++) {
        bcm_fw_name n;
        if (!names[i] || bcm_fw_parse_name(names[i], &n) || n.kind != kind)
            continue;
        if (!str_eq(n.chip, chip) || !str_eq(n.chiprev, chiprev) || !str_eq(n.board, board) ||
            !str_eq(n.vendor, vendor))
            continue;
        matches++;
        dotted += (size_t)is_dotted(n.version);
        if (best >= 0) {
            int v = bcm_fw_version_cmp(n.version, best_name.version);
            if (v < 0 || (v == 0 && strcmp(n.date, best_name.date) <= 0))
                continue;
        }
        best = (int)i;
        best_name = n;
    }
    if (matches > 1u && dotted != matches)
        return -1; /* several undated tags: no defensible order, fail closed */
    return best;
}

int bcm_fw_select_bt(const char *const *names, size_t count, bcm_fw_kind kind,
                     const char *chip, const char *chiprev, const char *board,
                     const char *vendor)
{
    int r;

    if (!names || (kind != BCM_FW_KIND_BT_FIRMWARE && kind != BCM_FW_KIND_BT_PATCH) ||
        !nonempty(chip) || !nonempty(chiprev) || !nonempty(board) || !nonempty(vendor))
        return -1;
    r = select_bt_vendor(names, count, kind, chip, chiprev, board, vendor);
    if (r < 0 && !str_eq(vendor, "GEN"))
        r = select_bt_vendor(names, count, kind, chip, chiprev, board, "GEN");
    return r;
}

/* ---- OTP ------------------------------------------------------------------------- */

#define OTP_SYS_VENDOR 0x15u
#define OTP_VENDOR_HDR 0x00000008u

static int otp_sys_vendor(const uint8_t *d, size_t size, bcm_otp_ids *out)
{
    size_t idx = 4, end;
    const char *p;

    if (size < 6u)
        return -1;
    if (((uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) |
         ((uint32_t)d[3] << 24)) != OTP_VENDOR_HDR)
        return -1;
    /* skip chip params string including its NUL */
    while (idx < size && d[idx])
        idx++;
    idx++;
    if (idx >= size)
        return -1;
    end = idx;
    while (end < size && d[end])
        end++;
    if (end >= size)
        return -1; /* board params must be NUL-terminated inside the record */

    memset(out, 0, sizeof(*out));
    p = (const char *)d + idx;
    while (*p == ' ')
        p++;
    while (*p) {
        char tag = *p++;
        const char *v;
        size_t n = 0;
        if (*p++ != '=')
            return -1;
        v = p;
        while (v[n] && v[n] != ' ')
            n++;
        if (n > BCM_OTP_PARAM_MAX - 1u)
            return -1;
        if (tag == 'M') {
            memcpy(out->module, v, n);
            out->module[n] = '\0';
        } else if (tag == 'V') {
            memcpy(out->vendor, v, n);
            out->vendor[n] = '\0';
        } else if (tag == 'm') {
            memcpy(out->version, v, n);
            out->version[n] = '\0';
        }
        p = v + n;
        while (*p == ' ')
            p++;
    }
    return out->module[0] && out->vendor[0] && out->version[0] ? 0 : -1;
}

int bcm_otp_parse(const uint8_t *otp, size_t size, bcm_otp_ids *out)
{
    size_t p = 0;
    int ret = -1;

    if (!otp || !out || size < 2u)
        return -1;
    while (p < size - 1u) {
        uint8_t type = otp[p], length = otp[p + 1u];
        if (type == 0)
            break;
        if (p + 2u + length > size)
            break;
        if (type == OTP_SYS_VENDOR) {
            bcm_otp_ids tmp;
            ret = otp_sys_vendor(otp + p + 2u, length, &tmp);
            if (ret == 0)
                *out = tmp;
        }
        p += 2u + length;
    }
    return ret;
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
    /* entries + final NUL for an unterminated last value + default boardrev + platform
     * macaddr entry + pad + token */
    return in_len + 1u + sizeof(nv_default_boardrev) + BCM_NVRAM_MACADDR_LEN + 1u + 3u + 4u;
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
    return bcm_nvram_build_image_mac(text, text_len, NULL, out, out_cap, out_len);
}

bcm_nvram_status bcm_nvram_build_image_mac(const char *text, size_t text_len,
                                           const uint8_t *mac, uint8_t *out, size_t out_cap,
                                           size_t *out_len)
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
                 * process_nvram; real macOS NVRAM files contain "key =value").  Any other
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
                    /* the platform address overrides the file's (strip_mac) */
                    if (mac && klen >= 7 && strncmp(text + entry, "macaddr", 7) == 0)
                        st = NV_COMMENT;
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
    if (mac) {
        static const char hex[] = "0123456789abcdef";
        char m[BCM_NVRAM_MACADDR_LEN];
        size_t k = 0;
        memcpy(m, "macaddr=", 8);
        k = 8;
        for (size_t i = 0; i < 6u; i++) {
            if (i)
                m[k++] = ':';
            m[k++] = hex[(mac[i] >> 4) & 0xfu];
            m[k++] = hex[mac[i] & 0xfu];
        }
        if (emit(out, out_cap, &len, m, k))
            return BCM_NVRAM_TOO_LARGE;
    }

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

static int hex_nibble_eq(uint8_t c, unsigned v)
{
    static const char lo[] = "0123456789abcdef", up[] = "0123456789ABCDEF";
    return c == (uint8_t)lo[v & 0xfu] || c == (uint8_t)up[v & 0xfu];
}

size_t bcm_redact_mac(uint8_t *buf, size_t len, const uint8_t *mac)
{
    size_t hits = 0, i, k;
    if (!buf || !mac)
        return 0;
    for (i = 0; i + 6u <= len; i++) {
        if (memcmp(buf + i, mac, 6) == 0) {
            memset(buf + i, 0, 6);
            hits++;
            i += 5;
            continue;
        }
        if (i + 17u <= len) {
            int m = 1;
            for (k = 0; k < 6 && m; k++) {
                const uint8_t *t = buf + i + 3u * k;
                m = hex_nibble_eq(t[0], (unsigned)mac[k] >> 4) && hex_nibble_eq(t[1], mac[k]) &&
                    (k == 5 || t[2] == ':');
            }
            if (m) {
                for (k = 0; k < 6; k++) {
                    buf[i + 3u * k] = 'x';
                    buf[i + 3u * k + 1u] = 'x';
                }
                hits++;
                i += 16;
            }
        }
    }
    return hits;
}

int bcm_mac_valid(const uint8_t mac[6])
{
    uint8_t any = 0;
    unsigned i;
    if (!mac)
        return 0;
    for (i = 0; i < 6u; i++)
        any |= mac[i];
    return any && !(mac[0] & 1u);
}

typedef struct bcm_acpi_arg {
    uint16_t type, dlen;
    const uint8_t *data;
} bcm_acpi_arg;

/* one argument at *p inside [*p, end): 0 and *p advanced, or -1 */
static int acpi_arg_next(const uint8_t **p, const uint8_t *end, bcm_acpi_arg *a)
{
    size_t size;
    if (!*p || end < *p || (size_t)(end - *p) < 4u)
        return -1;
    a->type = (uint16_t)((*p)[0] | (*p)[1] << 8);
    a->dlen = (uint16_t)((*p)[2] | (*p)[3] << 8);
    a->data = *p + 4;
    size = 4u + (a->dlen < 4u ? 4u : a->dlen);
    if ((size_t)(end - *p) < size)
        return -1;
    *p += size;
    return 0;
}

/* the value of local-mac-address: OK / INVALID / MALFORMED */
static int acpi_mac_value(const bcm_acpi_arg *v, uint8_t mac[6])
{
    if (v->type == 2u) {                                        /* Buffer */
        if (v->dlen != 6u)
            return BCM_ACPI_MAC_INVALID;
        memcpy(mac, v->data, 6);
    } else if (v->type == 3u) {                                 /* Package of integers */
        const uint8_t *q = v->data, *qe = v->data + v->dlen;
        unsigned k = 0;
        bcm_acpi_arg e;
        while (q < qe) {
            uint32_t lo;
            if (acpi_arg_next(&q, qe, &e) != 0)
                return BCM_ACPI_MAC_MALFORMED;
            if (k >= 6u || e.type != 0u || (e.dlen != 4u && e.dlen != 8u))
                return BCM_ACPI_MAC_INVALID;
            lo = (uint32_t)e.data[0] | (uint32_t)e.data[1] << 8 | (uint32_t)e.data[2] << 16 | (uint32_t)e.data[3] << 24;
            if (lo > 0xffu || (e.dlen == 8u && (e.data[4] | e.data[5] | e.data[6] | e.data[7])))
                return BCM_ACPI_MAC_INVALID;
            mac[k++] = (uint8_t)lo;
        }
        if (k != 6u)
            return BCM_ACPI_MAC_INVALID;
    } else {
        return BCM_ACPI_MAC_INVALID;
    }
    return bcm_mac_valid(mac) ? BCM_ACPI_MAC_OK : BCM_ACPI_MAC_INVALID;
}

int bcm_acpi_dsd_mac(const uint8_t *out, size_t len, uint8_t mac[6])
{
    static const uint8_t uuid[16] = {0x14, 0xd8, 0xff, 0xda, 0xba, 0x6e, 0x8c, 0x4d,
                                     0x8a, 0x91, 0xbc, 0x9b, 0xbf, 0x4a, 0xa3, 0x01};
    static const char key[] = "local-mac-address";
    const uint8_t *p, *end;
    uint32_t length, count, i;
    int found_uuid = 0, rc = BCM_ACPI_MAC_NO_UUID;
    if (mac)
        memset(mac, 0, 6);
    if (!out || !mac || len < 12u || out[0] != 'A' || out[1] != 'e' || out[2] != 'o' || out[3] != 'B')
        return BCM_ACPI_MAC_MALFORMED;
    length = (uint32_t)out[4] | (uint32_t)out[5] << 8 | (uint32_t)out[6] << 16 | (uint32_t)out[7] << 24;
    count = (uint32_t)out[8] | (uint32_t)out[9] << 8 | (uint32_t)out[10] << 16 | (uint32_t)out[11] << 24;
    if (length < 12u || length > len)
        return BCM_ACPI_MAC_MALFORMED;
    p = out + 12;
    end = out + length;
    for (i = 0; i < count; i += 2u) {
        bcm_acpi_arg u, props, kv, k, v;
        const uint8_t *q, *qe, *r, *re;
        if (acpi_arg_next(&p, end, &u) != 0 || i + 1u >= count || acpi_arg_next(&p, end, &props) != 0) {
            memset(mac, 0, 6);
            return BCM_ACPI_MAC_MALFORMED;
        }
        if (u.type != 2u || u.dlen != 16u || memcmp(u.data, uuid, 16) != 0 || props.type != 3u)
            continue;
        found_uuid = 1;
        q = props.data;
        qe = props.data + props.dlen;
        while (q < qe) {
            if (acpi_arg_next(&q, qe, &kv) != 0) {
                memset(mac, 0, 6);
                return BCM_ACPI_MAC_MALFORMED;
            }
            if (kv.type != 3u)
                continue;
            r = kv.data;
            re = kv.data + kv.dlen;
            if (acpi_arg_next(&r, re, &k) != 0 || acpi_arg_next(&r, re, &v) != 0) {
                memset(mac, 0, 6);
                return BCM_ACPI_MAC_MALFORMED;
            }
            if (k.type != 1u || k.dlen != sizeof(key) || memcmp(k.data, key, sizeof(key)) != 0)
                continue;
            rc = acpi_mac_value(&v, mac);
            if (rc != BCM_ACPI_MAC_OK)
                memset(mac, 0, 6);
            return rc;
        }
    }
    memset(mac, 0, 6);
    return found_uuid ? BCM_ACPI_MAC_NO_PROPERTY : rc;
}

int bcm_acpi_buffer(const uint8_t *out, size_t len, size_t max, const uint8_t **data, size_t *data_len)
{
    const uint8_t *p;
    uint32_t length;
    bcm_acpi_arg a;
    if (!data || !data_len)
        return -1;
    *data = NULL;
    *data_len = 0;
    if (!out || len < 12u || out[0] != 'A' || out[1] != 'e' || out[2] != 'o' || out[3] != 'B')
        return -1;
    length = (uint32_t)out[4] | (uint32_t)out[5] << 8 | (uint32_t)out[6] << 16 | (uint32_t)out[7] << 24;
    if (length < 12u || length > len || out[8] != 1u || out[9] || out[10] || out[11])
        return -1;
    p = out + 12;
    if (acpi_arg_next(&p, out + length, &a) != 0 || a.type != 2u || a.dlen == 0u || a.dlen > max)
        return -1;
    *data = a.data;
    *data_len = a.dlen;
    return 0;
}

uint32_t bcm_mac_source(int acpi_rc, int param_valid)
{
    if (acpi_rc == BCM_ACPI_MAC_OK)
        return 1u;
    return param_valid ? 2u : 0u;
}

