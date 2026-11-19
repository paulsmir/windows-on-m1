/* SPDX-License-Identifier: MIT */
/* See bcmbt_lescan.h. */
#include "bcmbt_lescan.h"

#include <string.h>

void bcmbt_lescan_init(bcmbt_lescan *l, uint32_t salt)
{
    memset(l, 0, sizeof(*l));
    l->salt = salt;
    l->scan_dup_last = 0xffu;
    l->rl_enable_last = 0xffu;
    l->rad_scan_enable = 0xffu;
    l->rad_scan_types = 0xffffu;
    l->rad_adv_enable = 0xffu;
}

unsigned bcmbt_lescan_class(uint8_t addr_type, const uint8_t *addr)
{
    if (addr_type == 0)
        return BCMBT_LES_PUBLIC;
    if (addr_type == 2 || addr_type == 3)
        return BCMBT_LES_IDENTITY;
    if (addr_type != 1 || !addr)
        return BCMBT_LES_OTHER;
    switch (addr[5] >> 6) {   /* most significant octet is last on the wire */
    case 3: return BCMBT_LES_STATIC;
    case 1: return BCMBT_LES_RESOLVABLE;
    case 0: return BCMBT_LES_NONRESOLVABLE;
    default: return BCMBT_LES_RESERVED;
    }
}

/* salted FNV-1a over the six address octets; memory only */
static uint32_t ahash(const bcmbt_lescan *l, const uint8_t *a)
{
    uint32_t h = 2166136261u ^ l->salt;
    unsigned i;
    for (i = 0; i < 6; i++)
        h = (h ^ a[i]) * 16777619u;
    return h;
}

static void inc(uint32_t *c)
{
    if (*c != 0xffffffffu)
        (*c)++;
}

/* AD structures: discoverable flag present (LE Limited or General), HID shape */
static void ad_scan(const uint8_t *d, size_t n, int *disc, int *hid)
{
    size_t i = 0;
    *disc = 0;
    *hid = 0;
    while (i < n) {
        size_t len = d[i], k;
        const uint8_t *v;
        if (len == 0 || len > n - i - 1)
            break;
        v = d + i + 2;
        switch (d[i + 1]) {
        case 0x01:   /* Flags */
            if (len >= 2 && (v[0] & 0x03u))
                *disc = 1;
            break;
        case 0x02: case 0x03:   /* 16-bit service UUIDs */
            for (k = 0; k + 2 <= len - 1; k += 2)
                if (bcmbt_get16(v + k) == 0x1812u)
                    *hid = 1;
            break;
        case 0x19:   /* Appearance: category 0x00F (HID) = 0x03C0..0x03FF */
            if (len >= 3 && (bcmbt_get16(v) >> 6) == 0x0Fu)
                *hid = 1;
            break;
        default:
            break;
        }
        i += len + 1;
    }
}

static int wl_find(const bcmbt_lescan *l, uint32_t h)
{
    uint32_t i;
    for (i = 0; i < l->wl_n && i < BCMBT_LES_WL; i++)
        if (l->wl_hash[i] == h)
            return (int)i;
    return -1;
}

/* one report, already bounded: evt (legacy numbering), connectable, Address_Type, address, data */
static void report(bcmbt_lescan *l, unsigned evt, int conn, uint8_t at, const uint8_t *a,
                   const uint8_t *d, size_t dl)
{
    unsigned cls = bcmbt_lescan_class(at, a);
    uint32_t h = ahash(l, a), i;
    int disc = 0, hid = 0;
    uint8_t f = 0;
    if (dl)
        ad_scan(d, dl, &disc, &hid);
    inc(&l->reports);
    inc(&l->evt[evt < BCMBT_LES_EVTS ? evt : BCMBT_LES_EVT_OTHER]);
    inc(&l->addr[cls]);
    if (conn) {
        inc(&l->conn_addr[cls]);
        f |= 1u;
        if (!disc) {
            inc(&l->conn_nondisc);
            f |= 2u;
        }
    }
    if (hid) {
        f |= 4u;
        l->hid_addr_mask |= 1u << cls;
        if (!conn)
            inc(&l->hid_other);
        else if (disc)
            inc(&l->hid_conn_disc);
        else
            inc(&l->hid_conn_nondisc);
    }
    if (wl_find(l, h) >= 0)
        inc(&l->from_wl);
    if (l->cc_valid && l->cc_hash == h)
        inc(&l->from_cc);
    if (l->peer_valid && l->peer_hash == h) {
        inc(&l->from_peer);
        if (conn)
            inc(&l->from_peer_conn);
    }
    for (i = 0; i < l->dist_n && i < BCMBT_LES_DISTINCT; i++) {
        if (l->dist_hash[i] == h) {
            l->dist_flags[i] |= f;
            return;
        }
    }
    if (l->dist_n < BCMBT_LES_DISTINCT) {
        l->dist_hash[l->dist_n] = h;
        l->dist_flags[l->dist_n] = f;
        l->dist_n++;
    } else {
        inc(&l->dist_over);
    }
}

static unsigned ext_evt(uint16_t t, int *conn)
{
    *conn = (t & 0x01u) != 0;
    if (t & 0x08u)
        return BCMBT_LES_SCAN_RSP;
    if ((t & 0x04u) && *conn)
        return BCMBT_LES_ADV_DIRECT_IND;
    if (*conn)
        return BCMBT_LES_ADV_IND;
    if (t & 0x02u)
        return BCMBT_LES_ADV_SCAN_IND;
    return BCMBT_LES_ADV_NONCONN_IND;
}

void bcmbt_lescan_event(bcmbt_lescan *l, const uint8_t *ev, size_t len)
{
    const uint8_t *p, *end;
    unsigned num, i;
    if (!l || !ev || len < 4 || ev[0] != 0x3e || (size_t)ev[1] + 2u != len)
        return;
    end = ev + len;
    switch (ev[2]) {
    case 0x02:   /* LE Advertising Report */
        num = ev[3];
        p = ev + 4;
        for (i = 0; i < num; i++) {
            size_t dl;
            if ((size_t)(end - p) < 10u) {
                inc(&l->bad_reports);
                return;
            }
            dl = p[8];
            if ((size_t)(end - p) < 10u + dl) {
                inc(&l->bad_reports);
                return;
            }
            report(l, p[0], p[0] == 0 || p[0] == 1, p[1], p + 2, p + 9, dl);
            p += 10u + dl;
        }
        break;
    case 0x0d:   /* LE Extended Advertising Report */
        num = ev[3];
        p = ev + 4;
        for (i = 0; i < num; i++) {
            size_t dl;
            int conn;
            unsigned e;
            if ((size_t)(end - p) < 24u) {
                inc(&l->bad_reports);
                return;
            }
            dl = p[23];
            if ((size_t)(end - p) < 24u + dl) {
                inc(&l->bad_reports);
                return;
            }
            e = ext_evt(bcmbt_get16(p), &conn);
            inc(&l->ext_reports);
            report(l, e, conn, p[2], p + 3, p + 24, dl);
            p += 24u + dl;
        }
        break;
    case 0x0b:   /* LE Directed Advertising Report */
        num = ev[3];
        p = ev + 4;
        for (i = 0; i < num; i++) {
            if ((size_t)(end - p) < 16u) {
                inc(&l->bad_reports);
                return;
            }
            inc(&l->direct_reports);
            report(l, BCMBT_LES_ADV_DIRECT_IND, 1, p[1], p + 2, NULL, 0);
            p += 16u;
        }
        break;
    case 0x01:   /* LE Connection Complete */
    case 0x0a:   /* LE Enhanced Connection Complete */
        if (len < 14u)
            return;
        if (ev[3] != 0) {
            inc(&l->conn_fail);
            return;
        }
        inc(&l->conn_ok);
        {   /* parameters: after the peer address (0x01) or after the two RPAs (0x0A) */
            size_t o = ev[2] == 0x01 ? 14u : 26u;
            if (len >= o + 6u) {
                l->rad_conn_iv_lat = (uint32_t)bcmbt_get16(ev + o) | (uint32_t)bcmbt_get16(ev + o + 2) << 16;
                l->rad_conn_timeout = bcmbt_get16(ev + o + 4);
            }
        }
        l->conn_role_mask |= 1u << (ev[6] & 7u);
        l->conn_peer_mask |= 1u << bcmbt_lescan_class(ev[7], ev + 8);
        l->peer_hash = ahash(l, ev + 8);
        l->peer_valid = 1;
        if (wl_find(l, l->peer_hash) >= 0)
            inc(&l->conn_from_wl);
        break;
    case 0x03:   /* LE Connection Update Complete: status, handle, interval, latency, timeout */
        if (len >= 12u && ev[3] == 0) {
            l->rad_conn_iv_lat = (uint32_t)bcmbt_get16(ev + 6) | (uint32_t)bcmbt_get16(ev + 8) << 16;
            l->rad_conn_timeout = bcmbt_get16(ev + 10);
            inc(&l->rad_conn_updates);
        }
        break;
    default:
        break;
    }
}

void bcmbt_lescan_command(bcmbt_lescan *l, const uint8_t *cmd, size_t len)
{
    const uint8_t *pr;
    size_t pl;
    uint16_t op;
    if (!l || !cmd || len < 3 || (size_t)cmd[2] + 3u != len)
        return;
    op = bcmbt_get16(cmd);
    pr = cmd + 3;
    pl = cmd[2];
    switch (op) {
    case 0x200b:   /* LE Set Scan Parameters: type, interval, window, own, filter */
        if (pl == 7) {
            l->scan_prm = (uint32_t)pr[0] | (uint32_t)pr[6] << 8 | (uint32_t)pr[5] << 16 | 1u << 24;
            l->scan_iw = (uint32_t)bcmbt_get16(pr + 1) | (uint32_t)bcmbt_get16(pr + 3) << 16;
        }
        break;
    case 0x2041:   /* LE Set Extended Scan Parameters: own, filter, phys, (type, interval, window)* */
        if (pl >= 8) {
            l->scan_prm = (uint32_t)pr[3] | (uint32_t)pr[1] << 8 | (uint32_t)pr[0] << 16 | 2u << 24;
            l->scan_iw = (uint32_t)bcmbt_get16(pr + 4) | (uint32_t)bcmbt_get16(pr + 6) << 16;
        }
        break;
    case 0x200c:   /* LE Set Scan Enable: enable, filter duplicates */
    case 0x2042:   /* extended: enable, filter duplicates, duration, period */
        if (pl >= 2) {
            inc(pr[0] ? &l->scan_on : &l->scan_off);
            l->scan_dup_last = pr[1];
        }
        break;
    case 0x200d:   /* LE Create Connection: interval, window, filter, peer type, peer, own, ... */
        inc(&l->create);
        if (pl >= 13) {
            unsigned cls = pr[4] ? 0xffu : bcmbt_lescan_class(pr[5], pr + 6);
            l->create_last = (uint32_t)pr[4] | (uint32_t)pr[5] << 8 | (uint32_t)pr[12] << 16 | (uint32_t)cls << 24;
            l->cc_valid = pr[4] == 0;
            if (l->cc_valid)
                l->cc_hash = ahash(l, pr + 6);
        }
        break;
    case 0x2043:   /* LE Extended Create Connection: filter, own, peer type, peer, phys, ... */
        inc(&l->create);
        inc(&l->create_ext);
        if (pl >= 10) {
            unsigned cls = pr[0] ? 0xffu : bcmbt_lescan_class(pr[2], pr + 3);
            l->create_last = (uint32_t)pr[0] | (uint32_t)pr[2] << 8 | (uint32_t)pr[1] << 16 | (uint32_t)cls << 24;
            l->cc_valid = pr[0] == 0;
            if (l->cc_valid)
                l->cc_hash = ahash(l, pr + 3);
        }
        break;
    case 0x200e:
        inc(&l->create_cancel);
        break;
    case 0x2010:   /* Clear Filter Accept (White) List */
        inc(&l->wl_clear);
        l->wl_n = 0;
        break;
    case 0x2011:   /* Add Device To Filter Accept List: type, address */
    case 0x2012:   /* Remove */
        inc(op == 0x2011 ? &l->wl_add : &l->wl_remove);
        if (pl >= 7) {
            uint32_t h = ahash(l, pr + 1);
            int k = wl_find(l, h);
            if (op == 0x2011) {
                l->wl_add_mask |= 1u << bcmbt_lescan_class(pr[0], pr + 1);
                if (k < 0) {
                    if (l->wl_n < BCMBT_LES_WL)
                        l->wl_hash[l->wl_n++] = h;
                    else
                        inc(&l->wl_over);
                }
            } else if (k >= 0) {
                l->wl_hash[k] = l->wl_hash[l->wl_n - 1u];
                l->wl_n--;
            }
        }
        break;
    case 0x2027: inc(&l->rl_add); break;
    case 0x2028: inc(&l->rl_remove); break;
    case 0x2029: inc(&l->rl_clear); break;
    case 0x202d:
        if (pl >= 1)
            l->rl_enable_last = pr[0];
        break;
    case 0x202e: inc(&l->rpa_timeout); break;
    case 0x204e: inc(&l->privacy_mode); break;
    case 0x2005: inc(&l->rand_addr); break;
    case 0x0c1a:   /* Write_Scan_Enable */
        if (pl == 1)
            l->rad_scan_enable = pr[0];
        break;
    case 0x0c1c:   /* Write Page Scan Activity: interval, window */
    case 0x0c1e:   /* Write Inquiry Scan Activity */
        if (pl == 4) {
            uint32_t v = (uint32_t)bcmbt_get16(pr) | (uint32_t)bcmbt_get16(pr + 2) << 16;
            if (op == 0x0c1c)
                l->rad_page_iw = v;
            else
                l->rad_inq_iw = v;
        }
        break;
    case 0x0c43:   /* Write Inquiry Scan Type */
        if (pl == 1)
            l->rad_scan_types = (l->rad_scan_types & 0xff00u) | pr[0];
        break;
    case 0x0c47:   /* Write Page Scan Type */
        if (pl == 1)
            l->rad_scan_types = (l->rad_scan_types & 0x00ffu) | (uint32_t)pr[0] << 8;
        break;
    case 0x2006:   /* LE Set Advertising Parameters: min, max, type, own, peer type, peer, map, filter */
        if (pl == 15) {
            l->rad_adv_interval = (uint32_t)bcmbt_get16(pr) | (uint32_t)bcmbt_get16(pr + 2) << 16;
            l->rad_adv_type_own = (uint32_t)pr[4] | (uint32_t)pr[5] << 8 | (uint32_t)pr[14] << 16;
        }
        break;
    case 0x200a:   /* LE Set Advertising Enable */
    case 0x2039:   /* LE Set Extended Advertising Enable: Enable first */
        if (pl >= 1)
            l->rad_adv_enable = pr[0];
        break;
    default:
        break;
    }
}

static uint32_t dist_count(const bcmbt_lescan *l, uint8_t f)
{
    uint32_t i, n = 0;
    for (i = 0; i < l->dist_n && i < BCMBT_LES_DISTINCT; i++)
        if ((l->dist_flags[i] & f) == f)
            n++;
    return n;
}

static const char *const names[BCMBT_LES_WORDS] = {
    "Reports", "ExtReports", "DirectReports", "BadReports",
    "Evt0", "Evt1", "Evt2", "Evt3", "Evt4", "Evt5",
    "Addr0", "Addr1", "Addr2", "Addr3", "Addr4", "Addr5", "Addr6",
    "ConnAddr0", "ConnAddr1", "ConnAddr2", "ConnAddr3", "ConnAddr4", "ConnAddr5", "ConnAddr6",
    "ConnNondisc", "HidConnDisc", "HidConnNondisc", "HidOther", "HidAddrMask",
    "Distinct", "DistinctOver", "DistinctConn", "DistinctNondisc", "DistinctHid",
    "WlSize", "WlOver", "FromWl", "FromCreate", "FromPeer", "FromPeerConn",
    "ScanPrm", "ScanIntWin", "ScanOn", "ScanOff", "ScanDupLast",
    "Create", "CreateExt", "CreateCancel", "CreateLast",
    "WlClear", "WlAdd", "WlRemove", "WlAddMask",
    "RlAdd", "RlRemove", "RlClear", "RlEnableLast",
    "RpaTimeout", "PrivacyMode", "RandAddr",
    "ConnOk", "ConnFail", "ConnPeerMask", "ConnRoleMask", "ConnFromWl",
    "RadScanEnable", "RadPageScanIW", "RadInqScanIW", "RadScanTypes", "RadAdvInterval",
    "RadAdvTypeOwn", "RadAdvEnable", "RadConnIvLat", "RadConnTimeout", "RadConnUpdates",
};

const char *bcmbt_lescan_name(unsigned i)
{
    return i < BCMBT_LES_WORDS ? names[i] : NULL;
}

uint32_t bcmbt_lescan_word(const bcmbt_lescan *l, unsigned i)
{
    if (!l || i >= BCMBT_LES_WORDS)
        return 0;
    if (i < 4) {
        const uint32_t v[4] = { l->reports, l->ext_reports, l->direct_reports, l->bad_reports };
        return v[i];
    }
    if (i < 10)
        return l->evt[i - 4];
    if (i < 17)
        return l->addr[i - 10];
    if (i < 24)
        return l->conn_addr[i - 17];
    switch (i) {
    case 24: return l->conn_nondisc;
    case 25: return l->hid_conn_disc;
    case 26: return l->hid_conn_nondisc;
    case 27: return l->hid_other;
    case 28: return l->hid_addr_mask;
    case 29: return l->dist_n;
    case 30: return l->dist_over;
    case 31: return dist_count(l, 1u);
    case 32: return dist_count(l, 2u);
    case 33: return dist_count(l, 4u);
    case 34: return l->wl_n;
    case 35: return l->wl_over;
    case 36: return l->from_wl;
    case 37: return l->from_cc;
    case 38: return l->from_peer;
    case 39: return l->from_peer_conn;
    case 40: return l->scan_prm;
    case 41: return l->scan_iw;
    case 42: return l->scan_on;
    case 43: return l->scan_off;
    case 44: return l->scan_dup_last;
    case 45: return l->create;
    case 46: return l->create_ext;
    case 47: return l->create_cancel;
    case 48: return l->create_last;
    case 49: return l->wl_clear;
    case 50: return l->wl_add;
    case 51: return l->wl_remove;
    case 52: return l->wl_add_mask;
    case 53: return l->rl_add;
    case 54: return l->rl_remove;
    case 55: return l->rl_clear;
    case 56: return l->rl_enable_last;
    case 57: return l->rpa_timeout;
    case 58: return l->privacy_mode;
    case 59: return l->rand_addr;
    case 60: return l->conn_ok;
    case 61: return l->conn_fail;
    case 62: return l->conn_peer_mask;
    case 63: return l->conn_role_mask;
    case 64: return l->conn_from_wl;
    case 65: return l->rad_scan_enable;
    case 66: return l->rad_page_iw;
    case 67: return l->rad_inq_iw;
    case 68: return l->rad_scan_types;
    case 69: return l->rad_adv_interval;
    case 70: return l->rad_adv_type_own;
    case 71: return l->rad_adv_enable;
    case 72: return l->rad_conn_iv_lat;
    case 73: return l->rad_conn_timeout;
    default: return l->rad_conn_updates;   /* 74 */
    }
}
