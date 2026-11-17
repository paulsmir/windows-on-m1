/* SPDX-License-Identifier: MIT */
/* See bcmbt_hci.h.  Behaviour follows Asahi hci_bcm4377.c and asahi-installer
 * asahi_firmware/bluetooth.py (both MIT / MIT option). */
#include "bcmbt_hci.h"

#include <string.h>

static const bcmbt_chip chips[] = {
    { 0x5fa0, 0x4377, 0x4120, 0x1800b000, 0x1810c000, 0, 0, 0, 1,
      BCMBT_HCI_OP_VS_PTB_4377, 0, "", BCMBT_Q_BROKEN_EXT_SCAN },
    { 0x5f69, 0x4378, 0x4120, 0x18002000, 0x1810a000, 0x18107000, 0, 0, 0,
      BCMBT_HCI_OP_VS_PTB_4378, 1, "b1 b3",
      BCMBT_Q_BROKEN_MWS_TRANSPORT | BCMBT_Q_BROKEN_LE_CODED | BCMBT_Q_FIXUP_LE_EXT_ADV_PHY },
    { 0x5f71, 0x4387, 0x413c, 0x18002000, 0x18109000, 0x18106000, 0, 1, 0,
      BCMBT_HCI_OP_VS_PTB_4378, 1, "c2",
      BCMBT_Q_BROKEN_MWS_TRANSPORT | BCMBT_Q_BROKEN_LE_CODED | BCMBT_Q_FIXUP_LE_EXT_ADV_PHY },
    { 0x5f72, 0x4388, 0x415c, 0x18002000, 0x18109000, 0x18106000, 0x200000, 0, 0,
      BCMBT_HCI_OP_VS_PTB_4378, 2, "",
      BCMBT_Q_BROKEN_MWS_TRANSPORT | BCMBT_Q_BROKEN_LE_CODED | BCMBT_Q_FIXUP_LE_EXT_ADV_PHY },
};

const bcmbt_chip *bcmbt_chip_by_pci(uint16_t pci_device)
{
    size_t i;
    for (i = 0; i < sizeof(chips) / sizeof(chips[0]); i++)
        if (chips[i].pci_device == pci_device)
            return &chips[i];
    return NULL;
}

unsigned bcmbt_cfg_windows(const bcmbt_chip *c, bcmbt_cfg_write out[5])
{
    unsigned n = 0;
    out[n].offset = BCMBT_PCIECFG_BAR0_WINDOW1; out[n++].value = c->bar0_window1;
    out[n].offset = BCMBT_PCIECFG_BAR0_WINDOW2; out[n++].value = c->bar0_window2;
    out[n].offset = BCMBT_PCIECFG_BAR0_CORE2_WINDOW1; out[n++].value = BCMBT_PCIECFG_BAR0_CORE2_WINDOW1_DEFAULT;
    if (c->bar0_core2_window2) {
        out[n].offset = BCMBT_PCIECFG_BAR0_CORE2_WINDOW2; out[n++].value = c->bar0_core2_window2;
    }
    out[n].offset = BCMBT_PCIECFG_BAR2_WINDOW; out[n++].value = BCMBT_PCIECFG_BAR2_WINDOW_DEFAULT;
    return n;
}

uint32_t bcmbt_subsys_ctrl(const bcmbt_chip *c, uint32_t current)
{
    if (c->clear_subsys_bit19)
        current &= ~BCMBT_SUBSYSTEM_CTRL_BIT19;
    return current | BCMBT_SUBSYSTEM_CTRL_SET_BIT16;
}

/* ---- OTP -------------------------------------------------------------------------- */
static int parse_params(const char *s, size_t n, char *dst, char want, int lower)
{
    size_t i = 0;
    while (i < n && s[i] == ' ')
        i++;
    while (i < n && s[i]) {
        char tag = s[i++];
        size_t start, len, k;
        if (i >= n || s[i] != '=')
            return BCMBT_E_PROTO;
        start = ++i;
        while (i < n && s[i] && s[i] != ' ')
            i++;
        len = i - start;
        if (len > BCMBT_OTP_MAX_PARAM_LEN - 1u)
            return BCMBT_E_PROTO;
        if (tag == want) {
            for (k = 0; k < len; k++) {
                char ch = s[start + k];
                dst[k] = (lower && ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
            }
            dst[len] = 0;
        }
        while (i < n && s[i] == ' ')
            i++;
    }
    return BCMBT_OK;
}

static int parse_sys_vendor(const uint8_t *p, size_t size, bcmbt_otp *out)
{
    size_t idx = 4, chip_start, chip_len, board_start, board_len;
    int rc;

    if (size < 6 || bcmbt_get32(p) != BCMBT_OTP_VENDOR_HDR)
        return BCMBT_E_PROTO;
    chip_start = idx;
    while (idx < size && p[idx])
        idx++;
    chip_len = idx - chip_start;
    idx++;
    if (idx >= size)
        return BCMBT_E_PROTO;
    board_start = idx;
    while (idx < size && p[idx])
        idx++;
    if (idx >= size)               /* the board string must be terminated in the record */
        return BCMBT_E_PROTO;
    board_len = idx - board_start;

    rc = parse_params((const char *)p + chip_start, chip_len, out->stepping, 's', 1);
    if (rc)
        return rc;
    rc = parse_params((const char *)p + board_start, board_len, out->vendor, 'V', 0);
    if (rc)
        return rc;
    if (!out->stepping[0] || !out->vendor[0])
        return BCMBT_E_PROTO;
    return BCMBT_OK;
}

int bcmbt_otp_parse(const uint8_t *otp, size_t size, bcmbt_otp *out)
{
    size_t i = 0;
    int rc = BCMBT_E_NOENT;

    if (!otp || !out)
        return BCMBT_E_INVAL;
    memset(out, 0, sizeof(*out));
    while (i + 1 < size) {
        uint8_t type = otp[i], length = otp[i + 1];
        if (type == 0)
            break;
        if (i + 2u + length > size)
            break;
        if (type == BCMBT_OTP_SYS_VENDOR) {
            memset(out, 0, sizeof(*out));
            rc = parse_sys_vendor(otp + i + 2, length, out);
        }
        i += 2u + length;
    }
    return rc;
}

const char *bcmbt_vendor_token(const char *v)
{
    if (!v)
        return NULL;
    if (!strcmp(v, "u")) return "USI";
    if (!strcmp(v, "m")) return "MUR";
    if (!strcmp(v, "a")) return "AMKOR";
    return NULL;
}

/* ---- firmware name ---------------------------------------------------------------- */
static int lc(int ch) { return (ch >= 'A' && ch <= 'Z') ? ch - 'A' + 'a' : ch; }

static int field_eq_ci(const char *f, size_t n, const char *s)
{
    size_t i;
    if (strlen(s) != n)
        return 0;
    for (i = 0; i < n; i++)
        if (lc((unsigned char)f[i]) != lc((unsigned char)s[i]))
            return 0;
    return 1;
}

static int field_eq(const char *f, size_t n, const char *s)
{
    return strlen(s) == n && !memcmp(f, s, n);
}

int bcmbt_fw_name_matches(const char *name, uint16_t chip_id, const char *stepping,
                          const char *board, const char *otp_vendor, const char *ext)
{
    const char *tok = bcmbt_vendor_token(otp_vendor);
    const char *f[32];
    size_t fl[32], nf = 0, len, elen, i, pcie = 32, vendors = 0;
    int vendor_ok = 0;
    char head[16];
    const char *dot;

    if (!name || !stepping || !board || !ext || !tok)
        return BCMBT_E_NOENT;
    len = strlen(name);
    elen = strlen(ext);
    if (len <= elen || strcmp(name + len - elen, ext) != 0)
        return BCMBT_E_NOENT;
    dot = name + len - elen;
    for (i = 0; name + i < dot && nf < 32;) {
        size_t s = i;
        while (name + i < dot && name[i] != '_')
            i++;
        f[nf] = name + s;
        fl[nf++] = i - s;
        if (name + i < dot)
            i++;
    }
    if (nf < 3)
        return BCMBT_E_NOENT;

    /* "BCM" + 4 hex digits of the chip + stepping, case-insensitive (b1 == B1) */
    {
        static const char hex[] = "0123456789abcdef";
        size_t sl = strlen(stepping);
        if (sl == 0 || sl > 4)
            return BCMBT_E_NOENT;
        head[0] = 'b'; head[1] = 'c'; head[2] = 'm';
        head[3] = hex[(chip_id >> 12) & 15]; head[4] = hex[(chip_id >> 8) & 15];
        head[5] = hex[(chip_id >> 4) & 15]; head[6] = hex[chip_id & 15];
        memcpy(head + 7, stepping, sl);
        head[7 + sl] = 0;
        if (!field_eq_ci(f[0], fl[0], head))
            return BCMBT_E_NOENT;
    }
    for (i = 1; i < nf; i++)
        if (field_eq(f[i], fl[i], "PCIE")) { pcie = i; break; }
    if (pcie >= nf)
        return BCMBT_E_NOENT;     /* UART images are never ours */
    i = pcie + 1;
    if (i < nf && field_eq(f[i], fl[i], "macOS"))
        i++;
    if (i < nf && field_eq(f[i], fl[i], "Willamette"))
        i++;
    if (i >= nf)
        return BCMBT_E_NOENT;
    {   /* board, with the ES2 suffix stripped as asahi-installer does */
        size_t bl = fl[i];
        if (bl > 3 && field_eq(f[i] + bl - 3, 3, "ES2"))
            bl -= 3;
        if (!field_eq_ci(f[i], bl, board))
            return BCMBT_E_NOENT;
    }
    /* exactly one known vendor token anywhere in the name, and it is ours */
    {
        static const char *const all[] = { "USI", "MUR", "AMKOR", "GEN" };
        size_t k;
        for (k = 0; k < 4; k++) {
            const char *p = name;
            int found = 0;
            while ((p = strstr(p, all[k])) != NULL && p < dot) { found = 1; break; }
            if (found) {
                vendors++;
                if (!strcmp(all[k], tok))
                    vendor_ok = 1;
            }
        }
    }
    if (vendors != 1 || !vendor_ok)
        return BCMBT_E_NOENT;
    if (strstr(name, "_DEV"))
        return BCMBT_E_NOENT;
    return BCMBT_OK;
}

/* ---- HCI ---------------------------------------------------------------------------- */
int bcmbt_hci_cmd(uint8_t *out, size_t cap, uint16_t opcode, const uint8_t *params, uint8_t plen)
{
    if (!out || (plen && !params))
        return BCMBT_E_INVAL;
    if (cap < 3u + plen)
        return BCMBT_E_TOOBIG;
    bcmbt_put16(out, opcode);
    out[2] = plen;
    if (plen)
        memcpy(out + 3, params, plen);
    return 3 + plen;
}

int bcmbt_hci_parse_cmd_event(const uint8_t *ev, size_t len, bcmbt_cmd_status *out)
{
    if (!ev || !out)
        return BCMBT_E_INVAL;
    memset(out, 0, sizeof(*out));
    if (len < 2 || (size_t)ev[1] + 2u != len)
        return BCMBT_E_PROTO;
    if (ev[0] == 0x0e) {
        if (ev[1] < 3)
            return BCMBT_E_PROTO;
        out->is_complete = 1;
        out->ncmd = ev[2];
        out->opcode = bcmbt_get16(ev + 3);
        if (ev[1] >= 4) {
            out->status = ev[5];
            out->ret = ev + 6;
            out->ret_len = (uint8_t)(ev[1] - 4u);
        }
        return 1;
    }
    if (ev[0] == 0x0f) {
        if (ev[1] != 4)
            return BCMBT_E_PROTO;
        out->status = ev[2];
        out->ncmd = ev[3];
        out->opcode = bcmbt_get16(ev + 4);
        return 1;
    }
    return 0;
}

/* ---- vendor setup -------------------------------------------------------------------- */
int bcmbt_cal_select(const bcmbt_chip *c, const char *stepping)
{
    const char *p;
    size_t sl;

    if (c->cal_mode == 0)
        return -1;
    if (c->cal_mode == 2)
        return 1;
    sl = strlen(stepping);
    for (p = c->bf_steppings; *p;) {
        size_t n = 0;
        while (p[n] && p[n] != ' ')
            n++;
        if (n == sl && !memcmp(p, stepping, n))
            return 1;
        p += n;
        while (*p == ' ')
            p++;
    }
    return 0;
}

size_t bcmbt_chunks(size_t size, size_t chunk)
{
    return (size + chunk - 1u) / chunk;
}

static int chunk_cmd(uint8_t *out, size_t cap, uint16_t opcode, const uint8_t *hdr, size_t hlen,
                     const uint8_t *data, size_t size, size_t chunk, size_t i)
{
    size_t n = bcmbt_chunks(size, chunk), off, take;
    uint8_t *p;

    if (!out || !data || size == 0 || i >= n || n > 0x10000u)
        return BCMBT_E_INVAL;
    if (cap < 3u + hlen + 2u + chunk)
        return BCMBT_E_TOOBIG;
    off = i * chunk;
    take = size - off < chunk ? size - off : chunk;
    bcmbt_put16(out, opcode);
    out[2] = (uint8_t)(hlen + 2u + chunk);
    p = out + 3;
    if (hlen)
        memcpy(p, hdr, hlen);
    p += hlen;
    bcmbt_put16(p, (uint16_t)(n - i - 1u));
    p += 2;
    memset(p, 0, chunk);
    memcpy(p, data + off, take);
    return (int)(3u + hlen + 2u + chunk);
}

int bcmbt_cal_cmd(uint8_t *out, size_t cap, const uint8_t *blob, size_t size, size_t i)
{
    static const uint8_t hdr[1] = { 0x03 };
    return chunk_cmd(out, cap, BCMBT_HCI_OP_VS_CALIBRATION, hdr, 1, blob, size, BCMBT_CAL_CHUNK, i);
}

int bcmbt_ptb_cmd(const bcmbt_chip *c, uint8_t *out, size_t cap, const uint8_t *ptb, size_t size,
                  size_t i)
{
    if (!c)
        return BCMBT_E_INVAL;
    if (c->ptb_opcode == BCMBT_HCI_OP_VS_PTB_4377) {
        if (i != 0 || !ptb || size == 0)
            return BCMBT_E_INVAL;
        if (size > 255u)
            return BCMBT_E_TOOBIG;
        return bcmbt_hci_cmd(out, cap, c->ptb_opcode, ptb, (uint8_t)size);
    }
    return chunk_cmd(out, cap, c->ptb_opcode, NULL, 0, ptb, size, BCMBT_PTB_CHUNK, i);
}

int bcmbt_ptb_failure_fatal(const bcmbt_chip *c)
{
    return c->ptb_opcode != BCMBT_HCI_OP_VS_PTB_4377;
}

/* ---- BD address ------------------------------------------------------------------------ */
int bcmbt_bdaddr_is_default(const bcmbt_chip *c, const uint8_t w[6])
{
    return w[0] == 0x93 && w[1] == 0x76 && w[2] == 0x00 && w[4] == (uint8_t)(c->id & 0xffu) &&
           w[5] == (uint8_t)(c->id >> 8);
}

void bcmbt_bdaddr_from_adt(const uint8_t adt[6], uint8_t wire[6])
{
    unsigned i;
    for (i = 0; i < 6; i++)
        wire[i] = adt[5 - i];
}

int bcmbt_bdaddr_usable(const bcmbt_chip *c, const uint8_t adt[6])
{
    uint8_t w[6];
    unsigned i, zero = 1, ones = 1;
    for (i = 0; i < 6; i++) {
        zero &= adt[i] == 0;
        ones &= adt[i] == 0xff;
    }
    if (zero || ones || (adt[0] & 1u))
        return 0;
    bcmbt_bdaddr_from_adt(adt, w);
    return !bcmbt_bdaddr_is_default(c, w);
}

/* ---- BthX ------------------------------------------------------------------------------ */
int bthx_write_parse(const uint8_t *in, size_t in_len, uint8_t *type, const uint8_t **pkt,
                     uint32_t *pkt_len)
{
    uint32_t dl;
    if (!in || !type || !pkt || !pkt_len || in_len < BTHX_CTX_HDR)
        return BCMBT_E_INVAL;
    dl = bcmbt_get32(in);
    if ((uint64_t)dl + BTHX_CTX_HDR > in_len)
        return BCMBT_E_INVAL;
    *type = in[4];
    *pkt = in + BTHX_CTX_HDR;
    *pkt_len = dl;
    if (*type == BTHX_TYPE_COMMAND) {
        if (dl < 3 || (uint32_t)in[7] + 3u != dl)
            return BCMBT_E_INVAL;
        if (dl > 258u)
            return BCMBT_E_TOOBIG;   /* hci_h2d footer is 264 */
        return BCMBT_OK;
    }
    if (*type == BTHX_TYPE_ACL) {
        if (dl < 4 || (uint32_t)bcmbt_get16(in + 7) + 4u != dl)
            return BCMBT_E_INVAL;
        if (dl > BCMBT_HCI_MAX_ACL)
            return BCMBT_E_TOOBIG;
        return BCMBT_OK;
    }
    return BCMBT_E_INVAL;
}

int bthx_read_fill(uint8_t *out, size_t cap, uint8_t type, const uint8_t *pkt, uint32_t len)
{
    if (!out || (len && !pkt))
        return BCMBT_E_INVAL;
    if ((uint64_t)len + BTHX_CTX_HDR > cap)
        return BCMBT_E_TOOBIG;
    bcmbt_put32(out, len);
    out[4] = type;
    if (len)
        memcpy(out + BTHX_CTX_HDR, pkt, len);
    return (int)(len + BTHX_CTX_HDR);
}

int bcmbt_d2h_validate(uint8_t type, const uint8_t *pkt, uint32_t len)
{
    if (!pkt)
        return BCMBT_E_PROTO;
    if (type == BTHX_TYPE_EVENT)
        return (len >= 2 && (uint32_t)pkt[1] + 2u == len) ? BCMBT_OK : BCMBT_E_PROTO;
    if (type == BTHX_TYPE_ACL)
        /* 0.0.12.0: the whole packet must fit the reader's buffer.  BthMini reads ACL
         * with 5 + MaxAclTransferInSize bytes (ReadAclMaxLength 1029, EXP2587), so a packet
         * longer than BCMBT_MAX_ACL_IN could never be read and would block every later
         * one; it is rejected here (counted, dropped) instead. */
        return (len >= 4 && (uint32_t)bcmbt_get16(pkt + 2) + 4u == len &&
                len <= BCMBT_MAX_ACL_IN) ? BCMBT_OK : BCMBT_E_PROTO;
    return BCMBT_E_PROTO;
}
