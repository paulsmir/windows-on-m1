/* SPDX-License-Identifier: MIT */
/* Host test of bcm_join.c (W5 rung 5a): join parameter layouts v0/v1 and the SET_SSID
 * fallback, wsec_key, the PSK-CCMP RSN IE, brcmfmac's link-event classification, assoc_info,
 * join version selection, the EAPOL pending counter.  Layouts are checked against mirrors
 * of fwil_types.h with offsetof. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_join.h"

/* fwil_types.h mirrors (natural alignment, as the firmware's) */
struct m_ssid { uint32_t len; uint8_t ssid[32]; };
struct m_scan { uint8_t scan_type; uint8_t pad[3]; uint32_t nprobes, active, passive, home; };
struct m_assoc0 { uint8_t bssid[6]; uint16_t bssid_cnt; uint32_t chanspec_num; uint16_t list[1]; };
struct m_assoc1 { uint16_t version, flags; uint8_t bssid[6]; uint16_t bssid_cnt; uint32_t chanspec_num; uint16_t list[1]; };
struct m_ext0 { struct m_ssid ssid; struct m_scan scan; struct m_assoc0 assoc; };
struct m_ext1 { uint16_t version; uint16_t pad; struct m_ssid ssid; struct m_scan scan; struct m_assoc1 assoc; };
struct m_join0 { struct m_ssid ssid; struct m_assoc0 assoc; };
struct m_join1 { struct m_ssid ssid; struct m_assoc1 assoc; };
struct m_key {
    uint32_t index, len; uint8_t data[32]; uint32_t pad_1[18]; uint32_t algo, flags; uint32_t pad_2[3];
    uint32_t iv_initialized, pad_3; struct { uint32_t hi; uint16_t lo; } rxiv; uint32_t pad_4[2]; uint8_t ea[6];
};

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8); }

/* 0.1.60.0: port authorization with a host supplicant (brcmfmac change_station: ioctl 121
 * SET_SCB_AUTHORIZE with the peer address when the port is authorized, 122 when cleared) and
 * the sta_info flags (brcmfmac fwil_types.h: WME 0x2, AUTHE 0x8, ASSOC 0x10, AUTHO 0x20; flags
 * at offset 8 of struct brcmf_sta_info_le: ver, len, cap, 2 bytes padding) */
static void test_scb_authorize(void)
{
    unsigned char b[16];
    uint32_t f = 0, ver = 0, len = 0;
    uint32_t key, p, g, sent;
    assert(BCM_C_SET_SCB_AUTHORIZE == 121u && BCM_C_SET_SCB_DEAUTHORIZE == 122u);
    assert(BCM_STA_AUTHO == 0x20u && BCM_STA_AUTHE == 0x8u && BCM_STA_ASSOC == 0x10u && BCM_STA_WME == 0x2u);
    /* exhaustive: authorize exactly once, only with the key on and both keys of the association in */
    for (key = 0; key < 3; key++)
        for (p = 0; p < 2; p++)
            for (g = 0; g < 2; g++)
                for (sent = 0; sent < 2; sent++)
                    assert(bcm_scb_auth_due(key, p, g, sent) == (key == 1 && p && g && !sent ? 1 : 0));
    /* deauthorize at disassociation only after an authorize of ours */
    assert(bcm_scb_deauth_due(1) == 1 && bcm_scb_deauth_due(0) == 0);
    /* sta_info decode */
    memset(b, 0, sizeof(b));
    b[0] = 4; b[1] = 0;            /* ver 4 */
    b[2] = 0x2c; b[3] = 0x01;      /* len 300 */
    b[4] = 0x11; b[5] = 0x04;      /* cap */
    b[6] = 0xee; b[7] = 0xee;      /* padding: never part of flags */
    b[8] = 0x3a; b[9] = 0x00; b[10] = 0x00; b[11] = 0x00;   /* WME|AUTHE|ASSOC|AUTHO */
    assert(bcm_sta_info_flags(b, 12, &f, &ver, &len) == 1);
    assert(f == 0x3au && ver == 4u && len == 300u);
    assert((f & BCM_STA_AUTHO) && (f & BCM_STA_ASSOC) && (f & BCM_STA_AUTHE));
    assert(bcm_sta_info_flags(b, 11, &f, &ver, &len) == 0);   /* short answer: no flags */
    b[8] = 0x18;                                              /* AUTHE|ASSOC, not authorized */
    assert(bcm_sta_info_flags(b, 16, &f, &ver, &len) == 1 && f == 0x18u && !(f & BCM_STA_AUTHO));
}

/* 0.1.63.0 / 0.1.64.0: production port authorization (EXP2700 X0: AUTHO never set with the
 * host supplicant; EXP2701 C5: 121 sets AUTHO and the associated scan stays CLEAN).
 * Exhaustive over every event sequence of length 1..6 (8 events), enabled 0/1, against the
 * contract (reference bookkeeping below):
 *  - nothing happens with the machine disabled;
 *  - SEND_AUTH in an association: at ASSOC_OPEN, or for a secured one once both keys are in;
 *    one retry of the first authorize, never after it was accepted (a rekey does nothing);
 *  - 0.1.64.0 / 0.1.66.0 repair: AUTHO_LOST after an accepted authorize re-sends, at most
 *    BCM_SCB_MAX_REPAIRS times per association; a failed repair or a loss beyond the bound asks
 *    for the FALLBACK once; after the fallback nothing more for the association;
 *  - SEND_DEAUTH only at DISASSOC and only after an accepted authorize of that association. */
static void test_scb_machine(void)
{
    static const uint32_t evs[8] = {BCM_SCBE_ASSOC_OPEN, BCM_SCBE_ASSOC_SECURE, BCM_SCBE_KEY_PTK, BCM_SCBE_KEY_GTK,
                                    BCM_SCBE_AUTH_OK, BCM_SCBE_AUTH_FAIL, BCM_SCBE_DISASSOC, BCM_SCBE_AUTHO_LOST};
    uint32_t len, code, en, total = 0, expect = 0, pw = 1;
    for (len = 1; len <= 7; len++) {
        pw *= 8u;
        expect += 2u * pw;
    }
    for (en = 0; en < 2; en++)
        for (len = 1; len <= 7; len++) {
            uint32_t n = 1, i;
            for (i = 0; i < len; i++)
                n *= 8u;
            for (code = 0; code < n; code++) {
                bcm_scb m;
                uint32_t c = code, k;
                int inassoc = 0, secure = 0, p = 0, g = 0, sends = 0, pending = 0, authed = 0, fb = 0;
                int repairs = 0, repairing = 0;
                bcm_scb_init(&m, en);
                for (k = 0; k < len; k++) {
                    uint32_t ev = evs[c % 8u], a, want = 0;
                    c /= 8u;
                    a = bcm_scb_event(&m, ev);
                    if (!en) {
                        assert(a == 0);
                        continue;
                    }
                    switch (ev) {
                    case BCM_SCBE_ASSOC_OPEN:
                    case BCM_SCBE_ASSOC_SECURE:
                        inassoc = 1; secure = ev == BCM_SCBE_ASSOC_SECURE;
                        p = g = authed = fb = repairs = repairing = 0;
                        sends = pending = secure ? 0 : 1;
                        want = secure ? 0u : BCM_SCBA_SEND_AUTH;
                        break;
                    case BCM_SCBE_KEY_PTK:
                    case BCM_SCBE_KEY_GTK:
                        if (ev == BCM_SCBE_KEY_PTK) p = 1; else g = 1;
                        if (inassoc && secure && p && g && sends == 0) {
                            sends = 1; pending = 1; want = BCM_SCBA_SEND_AUTH;
                        }
                        break;
                    case BCM_SCBE_AUTH_OK:
                        if (pending) { pending = 0; authed = 1; repairing = 0; }
                        break;
                    case BCM_SCBE_AUTH_FAIL:
                        if (pending && repairing) { pending = 0; repairing = 0; fb = 1; want = BCM_SCBA_FALLBACK; }
                        else if (pending && sends < 2) { sends++; want = BCM_SCBA_SEND_AUTH; }
                        else if (pending) { pending = 0; fb = 1; want = BCM_SCBA_FALLBACK; }
                        break;
                    case BCM_SCBE_AUTHO_LOST:
                        if (authed && !pending && !fb) {
                            if (repairs < (int)BCM_SCB_MAX_REPAIRS) { repairs++; repairing = 1; pending = 1; want = BCM_SCBA_SEND_AUTH; }
                            else { fb = 1; want = BCM_SCBA_FALLBACK; }
                        }
                        break;
                    case BCM_SCBE_DISASSOC:
                        want = authed ? BCM_SCBA_SEND_DEAUTH : 0u;
                        inassoc = secure = p = g = sends = pending = authed = fb = repairs = repairing = 0;
                        break;
                    default:
                        assert(0);
                    }
                    assert(a == want);
                    assert(m.authorized == (uint32_t)authed);
                    assert(m.fallback == (uint32_t)fb);
                    assert(m.repairs == (uint32_t)repairs);
                }
                total++;
            }
        }
    assert(total == expect);
}

/* 0.1.64.0: which connections the miniport accepts and how they are authorized.  Rule: a new
 * AKM or cipher is added only here, with its own row; anything not listed is refused at the
 * connect and is never authorized early (an RSN connection treated as open would get ioctl
 * 121 before its EAP / 4-way). */
static void test_conn_class(void)
{
    uint32_t v;
    for (v = 0; v < 64u; v++) {
        int psk = v & 1, open = (v >> 1) & 1, uc = (v >> 2) & 1, ucn = (v >> 3) & 1, mc = (v >> 4) & 1, mcn = (v >> 5) & 1;
        uint32_t want = (psk && uc && mc) ? BCM_CONN_PSK
                      : (open && ucn && mcn && !psk && !uc && !mc) ? BCM_CONN_OPEN : BCM_CONN_REFUSED;
        assert(bcm_conn_class((uint32_t)psk, (uint32_t)open, (uint32_t)uc, (uint32_t)ucn, (uint32_t)mc, (uint32_t)mcn) == want);
    }
    assert(bcm_scb_assoc_event(BCM_CONN_PSK) == BCM_SCBE_ASSOC_SECURE);
    assert(bcm_scb_assoc_event(BCM_CONN_OPEN) == BCM_SCBE_ASSOC_OPEN);
    assert(bcm_scb_assoc_event(BCM_CONN_REFUSED) == BCM_SCBE_ASSOC_SECURE);   /* never early */
    assert(bcm_scb_assoc_event(77u) == BCM_SCBE_ASSOC_SECURE);
    /* S1 (0.1.63.0 review): a firmware roam would bypass the machine - the roam engine is
     * refused while authorization is on */
    assert(bcm_roam_engine_allowed(1, 1) == 0 && bcm_roam_engine_allowed(1, 0) == 0);
    assert(bcm_roam_engine_allowed(0, 1) == 1 && bcm_roam_engine_allowed(0, 0) == 0);
}

/* 0.1.65.0 (WIFI-DONE-PLAN D9): how many distinct BSSIDs Windows offered for the profile -
 * counts only, no address leaves the driver */
static void test_bss_distinct(void)
{
    uint8_t m[5 * 6];
    memset(m, 0, sizeof m);
    assert(bcm_bss_distinct(m, 0) == 0);
    m[5] = 1; m[11] = 2; m[17] = 1; m[23] = 3; m[29] = 2;      /* 1, 2, 1, 3, 2 */
    assert(bcm_bss_distinct(m, 5) == 3);
    assert(bcm_bss_distinct(m, 1) == 1);
    m[12] = 0x80;                                               /* third differs in byte 0 now */
    assert(bcm_bss_distinct(m, 5) == 4);
    assert(bcm_bss_distinct(NULL, 3) == 0);
}

/* 0.1.66.0 (review W3): a transient AUTHO clear must not use up the association's repairs.
 * The AUTHO observations (post-key, post-scan, 2-s sample) go through bcm_scb_autho: a set
 * reading resets the run, an unreadable one changes nothing, BCM_SCB_AUTHO_DEBOUNCE clear
 * readings in a row raise AUTHO_LOST once.  Repairs: up to BCM_SCB_MAX_REPAIRS per
 * association, then the fallback. */
static void test_scb_autho_debounce(void)
{
    bcm_scb m;
    uint32_t r, code, len, a;
    assert(BCM_SCB_AUTHO_DEBOUNCE == 2u && BCM_SCB_MAX_REPAIRS == 3u);
    /* not authorized: observations do nothing */
    bcm_scb_init(&m, 1);
    assert(bcm_scb_autho(&m, 1, 0) == 0 && bcm_scb_autho(&m, 1, 0) == 0 && m.clear_run == 0);
    /* authorized open association */
    assert(bcm_scb_event(&m, BCM_SCBE_ASSOC_OPEN) == BCM_SCBA_SEND_AUTH);
    assert(bcm_scb_event(&m, BCM_SCBE_AUTH_OK) == 0 && m.authorized);
    /* one clear reading between set readings: nothing (transient) */
    assert(bcm_scb_autho(&m, 1, 0) == 0);
    assert(bcm_scb_autho(&m, 1, 1) == 0 && m.clear_run == 0);
    assert(bcm_scb_autho(&m, 1, 0) == 0);
    assert(bcm_scb_autho(&m, 0, 0) == 0 && m.clear_run == 1);     /* unreadable: no change */
    assert(m.repairs == 0);
    assert(bcm_scb_autho(&m, 1, 1) == 0 && m.clear_run == 0);
    /* repairs: three, each after two clear readings in a row, each accepted */
    for (r = 1; r <= 3; r++) {
        assert(bcm_scb_autho(&m, 1, 0) == 0);
        assert(bcm_scb_autho(&m, 1, 0) == BCM_SCBA_SEND_AUTH);
        assert(m.repairs == r && m.pending);
        assert(bcm_scb_event(&m, BCM_SCBE_AUTH_OK) == 0 && !m.pending);
        assert(bcm_scb_autho(&m, 1, 1) == 0);
    }
    /* a fourth confirmed loss: the fallback, once; then nothing */
    assert(bcm_scb_autho(&m, 1, 0) == 0);
    assert(bcm_scb_autho(&m, 1, 0) == BCM_SCBA_FALLBACK && m.fallback);
    assert(bcm_scb_autho(&m, 1, 0) == 0 && bcm_scb_autho(&m, 1, 0) == 0);
    /* a failed repair asks for the fallback at once */
    bcm_scb_init(&m, 1);
    (void)bcm_scb_event(&m, BCM_SCBE_ASSOC_OPEN);
    (void)bcm_scb_event(&m, BCM_SCBE_AUTH_OK);
    (void)bcm_scb_autho(&m, 1, 0);
    assert(bcm_scb_autho(&m, 1, 0) == BCM_SCBA_SEND_AUTH);
    assert(bcm_scb_event(&m, BCM_SCBE_AUTH_FAIL) == BCM_SCBA_FALLBACK && m.fallback && m.repairs == 1);
    /* disabled machine: nothing */
    bcm_scb_init(&m, 0);
    assert(bcm_scb_autho(&m, 1, 0) == 0 && bcm_scb_autho(&m, 1, 0) == 0);
    /* exhaustive over observation strings up to length 10 on an authorized association
     * (observations: 0 set, 1 clear, 2 unreadable): AUTHO_LOST fires exactly when the readable
     * readings end in two clears in a row since the last set or the last fire */
    for (len = 1; len <= 10; len++) {
        uint32_t n = 1, i;
        for (i = 0; i < len; i++)
            n *= 3u;
        for (code = 0; code < n; code++) {
            uint32_t c = code, run = 0;
            bcm_scb_init(&m, 1);
            (void)bcm_scb_event(&m, BCM_SCBE_ASSOC_OPEN);
            (void)bcm_scb_event(&m, BCM_SCBE_AUTH_OK);
            for (i = 0; i < len; i++) {
                uint32_t o = c % 3u, want = 0, fb0 = m.fallback;
                c /= 3u;
                if (o == 0) run = 0;
                else if (o == 1 && ++run >= 2u) { run = 0; want = 1; }
                a = bcm_scb_autho(&m, o != 2u, o == 0u);
                if (want && !fb0)
                    assert(a == BCM_SCBA_SEND_AUTH || a == BCM_SCBA_FALLBACK);
                else
                    assert(a == 0);
                if (a == BCM_SCBA_SEND_AUTH)
                    (void)bcm_scb_event(&m, BCM_SCBE_AUTH_OK);
                assert(m.clear_run == run);
            }
        }
    }
}

/* 0.1.66.0 (review W1): no LINK_STATE indication with a speed of 0.  0.1.67.0 (review R1):
 * sta_info can keep rx_rate 0 on an idle link, which would block every indication - an unknown
 * direction takes the other one's speed (the PHY rate of the link); both unknown = nothing */
static void test_linkq_no_zero_speed(void)
{
    bcm_linkq lq;
    bcm_linkq_reset(&lq);
    assert(bcm_linkq_update(&lq, 70, 0, 0) == 0 && !lq.primed && lq.indicated == 0);
    assert(bcm_linkq_update(&lq, 70, 40000, 0) == 1 && lq.tx == 40000u && lq.rx == 40000u);   /* rx <- tx */
    assert(bcm_linkq_update(&lq, 70, 40000, 20000) == 1 && lq.rx == 20000u);   /* real rx: -50 % */
    assert(bcm_linkq_update(&lq, 90, 0, 0) == 1 && lq.tx == 40000u && lq.rx == 20000u);   /* last known */
    bcm_linkq_reset(&lq);
    assert(bcm_linkq_update(&lq, 60, 0, 30000) == 1 && lq.tx == 30000u && lq.rx == 30000u);   /* tx <- rx */
    assert(lq.tx != 0 && lq.rx != 0);
}

/* 0.1.70.2: what Windows asked for in TASK_CONNECT (WDI_AUTH_ALGO / WDI_CIPHER_ALGO values) */
static void test_algo_masks(void)
{
    static const uint32_t psk[] = {7u};                       /* RSNA_PSK */
    static const uint32_t mixed[] = {1u, 7u, 9u, 0x80000001u}; /* OPEN, RSNA_PSK, WPA3_SAE, IHV */
    static const uint32_t ccmp[] = {4u};
    static const uint32_t odd[] = {0u, 2u, 4u, 0x0du, 0x100u, 0x101u};
    assert(bcm_auth_mask(psk, 1) == 0x80u);
    assert(bcm_auth_mask(mixed, 4) == ((1u << 1) | (1u << 7) | (1u << 9) | 0x80000000u));
    assert(bcm_auth_mask(NULL, 0) == 0u);
    assert(bcm_cipher_mask16(ccmp, 1) == 0x10u);
    assert(bcm_cipher_mask16(odd, 6) == (0x1u | 0x4u | 0x10u | (1u << 13) | 0x8000u));
    assert(bcm_cipher_mask16(NULL, 0) == 0u);
}

/* 0.1.70.3 (P3, WIFI-PMF-DESIGN.md): PMF plan, RSN IE with MFP bits, group management cipher,
 * IGTK key plan */
static void test_pmf(void)
{
    uint32_t fw = 99, caps = 99, idx = 0, fl = 0;
    uint8_t ie[64], base[22];
    size_t n;
    /* plan: ap class 2 / 1 / 0 / -1 x host MFPEnabled */
    assert(bcm_mfp_plan(2, 1, &fw, &caps) == 0 && fw == 2u && caps == (BCM_RSN_CAP_MFPC | BCM_RSN_CAP_MFPR));
    assert(bcm_mfp_plan(2, 0, &fw, &caps) == 0x12u && fw == 0u && caps == 0u);
    assert(bcm_mfp_plan(1, 1, &fw, &caps) == 0 && fw == 1u && caps == BCM_RSN_CAP_MFPC);   /* PMF used, as Linux */
    assert(bcm_mfp_plan(1, 0, &fw, &caps) == 0 && fw == 0u && caps == 0u);
    assert(bcm_mfp_plan(0, 1, &fw, &caps) == 0 && fw == 0u && caps == 0u);
    assert(bcm_mfp_plan(-1, 1, &fw, &caps) == 0 && fw == 0u && caps == 0u);
    /* RSN IE: caps 0 is byte-identical to today's IE; MFP adds caps, PMKID count 0, BIP-CMAC-128 */
    assert(bcm_rsn_ie_psk_ccmp(base, sizeof(base)) == 22);
    n = bcm_rsn_ie_psk_ccmp_mfp(ie, sizeof(ie), 0);
    assert(n == 22 && memcmp(ie, base, 22) == 0);
    n = bcm_rsn_ie_psk_ccmp_mfp(ie, sizeof(ie), BCM_RSN_CAP_MFPC);
    assert(n == 28 && ie[1] == 26 && ie[20] == 0x80 && ie[21] == 0 && ie[22] == 0 && ie[23] == 0);
    assert(ie[24] == 0x00 && ie[25] == 0x0f && ie[26] == 0xac && ie[27] == 6);
    assert(bcm_rsn_mfp(ie, n) == 1 && bcm_rsn_gmgmt_ok(ie, n) == 1);
    n = bcm_rsn_ie_psk_ccmp_mfp(ie, sizeof(ie), BCM_RSN_CAP_MFPC | BCM_RSN_CAP_MFPR);
    assert(n == 28 && ie[20] == 0xc0 && bcm_rsn_mfp(ie, n) == 2);
    assert(bcm_rsn_ie_psk_ccmp_mfp(ie, 27, BCM_RSN_CAP_MFPC) == 0 && bcm_rsn_ie_psk_ccmp_mfp(ie, 21, 0) == 0);
    /* group management cipher of the AP: absent (default CMAC-128) ok, CMAC-128 ok, GMAC-256 not */
    assert(bcm_rsn_gmgmt_ok(base, 22) == 1);
    n = bcm_rsn_ie_psk_ccmp_mfp(ie, sizeof(ie), BCM_RSN_CAP_MFPC);
    ie[27] = 12;                                   /* BIP-GMAC-256 */
    assert(bcm_rsn_gmgmt_ok(ie, n) == 0);
    {
        uint8_t pm[64];
        /* a PMKID list of one entry before the group management cipher */
        memcpy(pm, ie, 22);
        pm[22] = 1; pm[23] = 0;
        memset(pm + 24, 0xab, 16);
        pm[40] = 0x00; pm[41] = 0x0f; pm[42] = 0xac; pm[43] = 6;
        pm[1] = 42;
        assert(bcm_rsn_gmgmt_ok(pm, 44) == 1);
        pm[43] = 13;                               /* BIP-CMAC-256 */
        assert(bcm_rsn_gmgmt_ok(pm, 44) == 0);
        pm[1] = 41;                                /* truncated suite */
        assert(bcm_rsn_gmgmt_ok(pm, 43) == -1);
    }
    /* IGTK (type 3): BIP, key id 4 / 5, 16 bytes -> index = id, PRIMARY; else refused */
    assert(bcm_key_plan(1, 3, 0, 4, 16, &idx, &fl) == 0 && idx == 4 && fl == BCM_KEY_PRIMARY);
    assert(bcm_key_plan(1, 3, 0, 5, 16, &idx, &fl) == 0 && idx == 5);
    assert(bcm_key_plan(1, 3, 0, 1, 16, &idx, &fl) == -1 && bcm_key_plan(1, 3, 0, 6, 16, &idx, &fl) == -1);
    assert(bcm_key_plan(1, 3, 0, 4, 32, &idx, &fl) == -1 && bcm_key_plan(0, 3, 0, 4, 16, &idx, &fl) == -1);
    assert(bcm_key_plan(1, 4, 0, 6, 16, &idx, &fl) == -1);              /* BIGTK: not offered */
    assert(bcm_key_plan(1, 2, 0, 1, 16, &idx, &fl) == 0 && idx == 1);   /* GTK unchanged */
}

/* 0.1.70.3 review condition 1: the AP's AKM list (RSN IE) as a mask, and the plan refusal when
 * no suite we can do (PSK, 00-0F-AC:2) is offered */
static size_t rsn_with_akms(uint8_t *ie, const uint8_t *akm, size_t n)
{
    size_t o = 0, i;
    ie[o++] = 0x30;
    ie[o++] = 0;
    ie[o++] = 1; ie[o++] = 0;                                     /* version */
    ie[o++] = 0x00; ie[o++] = 0x0f; ie[o++] = 0xac; ie[o++] = 4;  /* group CCMP */
    ie[o++] = 1; ie[o++] = 0;
    ie[o++] = 0x00; ie[o++] = 0x0f; ie[o++] = 0xac; ie[o++] = 4;  /* pairwise CCMP */
    ie[o++] = (uint8_t)n; ie[o++] = 0;
    for (i = 0; i < n; i++) {
        ie[o++] = 0x00; ie[o++] = 0x0f; ie[o++] = 0xac; ie[o++] = akm[i];
    }
    ie[o++] = 0xc0; ie[o++] = 0;                                  /* MFPC | MFPR */
    ie[1] = (uint8_t)(o - 2u);
    return o;
}

static void test_akm(void)
{
    uint8_t ie[64];
    size_t n;
    static const uint8_t a2[1] = {2}, a26[2] = {2, 6}, a6[1] = {6}, a68[2] = {6, 8};
    n = rsn_with_akms(ie, a2, 1);
    assert(bcm_rsn_akm_mask(ie, n) == (1u << 2) && bcm_akm_plan(bcm_rsn_akm_mask(ie, n)) == 0);
    n = rsn_with_akms(ie, a26, 2);
    assert(bcm_rsn_akm_mask(ie, n) == ((1u << 2) | (1u << 6)) && bcm_akm_plan(bcm_rsn_akm_mask(ie, n)) == 0);
    n = rsn_with_akms(ie, a6, 1);
    assert(bcm_rsn_akm_mask(ie, n) == (1u << 6) && bcm_akm_plan(bcm_rsn_akm_mask(ie, n)) == 0x15u);
    n = rsn_with_akms(ie, a68, 2);
    assert(bcm_rsn_akm_mask(ie, n) == ((1u << 6) | (1u << 8)) && bcm_akm_plan(bcm_rsn_akm_mask(ie, n)) == 0x15u);
    /* a vendor OUI suite -> bit 31; unknown / malformed -> 0 and no refusal (the firmware decides) */
    n = rsn_with_akms(ie, a2, 1);
    ie[16] = 0x00; ie[17] = 0x50; ie[18] = 0xf2;                  /* the one AKM now vendor OUI */
    assert(bcm_rsn_akm_mask(ie, n) == 0x80000000u && bcm_akm_plan(0x80000000u) == 0x15u);
    assert(bcm_rsn_akm_mask(ie, 15) == 0 && bcm_akm_plan(0) == 0);   /* truncated in the AKM list */
    assert(bcm_rsn_akm_mask(NULL, 0) == 0);
    {
        uint8_t big[8] = {0x30, 6, 1, 0, 0x00, 0x0f, 0xac, 4};      /* no pairwise / AKM lists */
        assert(bcm_rsn_akm_mask(big, sizeof(big)) == 0);
    }
}

int main(void)
{
    test_scb_authorize();
    test_scb_machine();
    test_conn_class();
    test_bss_distinct();
    test_scb_autho_debounce();
    test_linkq_no_zero_speed();
    test_algo_masks();
    test_pmf();
    test_akm();
    static const uint8_t ssid[5] = {'t', 'e', 's', 't', '1'};
    static const uint8_t bssid[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    uint8_t b[512], f[512];
    size_t n, m;

    /* sizes and offsets from the mirrors */
    assert(sizeof(struct m_ssid) == 36 && sizeof(struct m_scan) == 20);
    assert(offsetof(struct m_assoc0, list) == BCM_ASSOC0_BASE && offsetof(struct m_assoc1, list) == BCM_ASSOC1_BASE);
    assert(offsetof(struct m_ext0, assoc) + BCM_ASSOC0_BASE == BCM_EXTJOIN0_BASE);
    assert(offsetof(struct m_ext1, assoc) + BCM_ASSOC1_BASE == BCM_EXTJOIN1_BASE);
    assert(offsetof(struct m_join0, assoc) + BCM_ASSOC0_BASE == BCM_JOIN0_BASE);
    assert(offsetof(struct m_join1, assoc) + BCM_ASSOC1_BASE == BCM_JOIN1_BASE);
    assert(offsetof(struct m_key, ea) + 6 <= BCM_WSEC_KEY_LEN && sizeof(struct m_key) == BCM_WSEC_KEY_LEN);

    /* ext join v0, one chanspec (brcmf_get_struct_for_connect_v0) */
    memset(b, 0xa5, sizeof(b));
    n = bcm_extjoin_build(b, sizeof(b), 0, ssid, 5, bssid, 0xd024);
    assert(n == BCM_EXTJOIN0_BASE + 2);
    assert(rd32(b) == 5 && memcmp(b + 4, ssid, 5) == 0 && b[4 + 5] == 0 && b[35] == 0);
    {
        const uint8_t *s = b + offsetof(struct m_ext0, scan);
        assert(s[0] == 0 && s[1] == 0 && s[2] == 0 && s[3] == 0);
        assert(rd32(s + 4) == 320 / 20 && rd32(s + 8) == 320 && rd32(s + 12) == 400 && rd32(s + 16) == 0xffffffffu);
    }
    {
        const uint8_t *a = b + offsetof(struct m_ext0, assoc);
        assert(memcmp(a, bssid, 6) == 0 && rd16(a + 6) == 0 && rd32(a + 8) == 1 && rd16(a + 12) == 0xd024);
    }
    /* no channel: -1 times, chanspec_num 0, base size; broadcast BSSID when none */
    n = bcm_extjoin_build(b, sizeof(b), 0, ssid, 5, NULL, 0);
    assert(n == BCM_EXTJOIN0_BASE);
    {
        const uint8_t *s = b + offsetof(struct m_ext0, scan), *a = b + offsetof(struct m_ext0, assoc);
        static const uint8_t bc[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        assert(rd32(s + 4) == 0xffffffffu && rd32(s + 8) == 0xffffffffu && rd32(s + 12) == 0xffffffffu);
        assert(memcmp(a, bc, 6) == 0 && rd32(a + 8) == 0);
    }
    /* ext join v1 */
    n = bcm_extjoin_build(b, sizeof(b), 1, ssid, 5, bssid, 0xd024);
    assert(n == BCM_EXTJOIN1_BASE + 2);
    assert(rd16(b) == 1 && rd32(b + 4) == 5 && memcmp(b + 8, ssid, 5) == 0);
    {
        const uint8_t *a = b + offsetof(struct m_ext1, assoc);
        assert(rd16(a) == 1 && rd16(a + 2) == 0 && memcmp(a + 4, bssid, 6) == 0 && rd32(a + 12) == 1 && rd16(a + 16) == 0xd024);
    }
    /* fallback SET_SSID params from the ext form (brcmf_get_join_from_ext_join_v0/v1) */
    n = bcm_extjoin_build(b, sizeof(b), 0, ssid, 5, bssid, 0xd024);
    m = bcm_join_from_ext(f, sizeof(f), 0, b, n);
    assert(m == BCM_JOIN0_BASE + 2 && memcmp(f, b, 36) == 0 &&
           memcmp(f + offsetof(struct m_join0, assoc), b + offsetof(struct m_ext0, assoc), BCM_ASSOC0_BASE + 2) == 0);
    n = bcm_extjoin_build(b, sizeof(b), 1, ssid, 5, bssid, 0xd024);
    m = bcm_join_from_ext(f, sizeof(f), 1, b, n);
    assert(m == BCM_JOIN1_BASE + 2 && memcmp(f, b + 4, 36) == 0 &&
           memcmp(f + offsetof(struct m_join1, assoc), b + offsetof(struct m_ext1, assoc), BCM_ASSOC1_BASE + 2) == 0);
    /* refusals: unknown version, SSID too long / empty, no room */
    assert(bcm_extjoin_build(b, sizeof(b), 2, ssid, 5, bssid, 0) == 0);
    assert(bcm_extjoin_build(b, sizeof(b), 0, ssid, 33, bssid, 0) == 0);
    assert(bcm_extjoin_build(b, sizeof(b), 0, ssid, 0, bssid, 0) == 0);
    assert(bcm_extjoin_build(b, BCM_EXTJOIN0_BASE + 1, 0, ssid, 5, bssid, 0xd024) == 0);
    assert(bcm_join_from_ext(f, sizeof(f), 0, b, 10) == 0);

    /* join version (feature.c): join_ver major, else wlc_ver rules */
    assert(bcm_join_version(1, 1, 0, 0, 0) == 1 && bcm_join_version(1, 0, 0, 0, 0) == 0);
    assert(bcm_join_version(0, 0, 1, 17, 0) == 1);
    assert(bcm_join_version(0, 0, 1, 16, 1) == 1 && bcm_join_version(0, 0, 1, 16, 0) == 0);
    assert(bcm_join_version(0, 0, 1, 14, 2) == 1 && bcm_join_version(0, 0, 1, 14, 4) == 1 &&
           bcm_join_version(0, 0, 1, 14, 3) == 0);
    assert(bcm_join_version(0, 0, 0, 0, 0) == 0);
    assert(bcm_join_version(1, 7, 0, 0, 0) == -1);   /* unknown major: refuse, never guess */

    /* wsec_key: pairwise CCMP and group CCMP with RSC; delete */
    {
        uint8_t key[16];
        unsigned i;
        for (i = 0; i < 16; i++)
            key[i] = (uint8_t)(0x40 + i);
        memset(b, 0xa5, sizeof(b));
        n = bcm_wsec_key_build(b, sizeof(b), 0, key, 16, BCM_CRYPTO_ALGO_AES_CCM, BCM_KEY_PRIMARY, bssid, 0, 0, 0);
        assert(n == BCM_WSEC_KEY_LEN);
        assert(rd32(b + offsetof(struct m_key, index)) == 0 && rd32(b + offsetof(struct m_key, len)) == 16);
        assert(memcmp(b + offsetof(struct m_key, data), key, 16) == 0 && b[offsetof(struct m_key, data) + 16] == 0);
        assert(rd32(b + offsetof(struct m_key, algo)) == 4 && rd32(b + offsetof(struct m_key, flags)) == 2);
        assert(rd32(b + offsetof(struct m_key, iv_initialized)) == 0);
        assert(memcmp(b + offsetof(struct m_key, ea), bssid, 6) == 0);
        /* group: index 1, no peer, RSC 48-bit PN 0x0000_1122_3344 -> hi 0x1122? lo 0x3344 */
        n = bcm_wsec_key_build(b, sizeof(b), 1, key, 16, BCM_CRYPTO_ALGO_AES_CCM, 0, NULL, 0x00001122u, 0x3344u, 1);
        assert(n == BCM_WSEC_KEY_LEN && rd32(b) == 1 && rd32(b + offsetof(struct m_key, flags)) == 0);
        assert(rd32(b + offsetof(struct m_key, rxiv.hi)) == 0x1122u && rd16(b + offsetof(struct m_key, rxiv.lo)) == 0x3344u);
        assert(rd32(b + offsetof(struct m_key, iv_initialized)) == 1);
        {
            static const uint8_t z[6] = {0};
            assert(memcmp(b + offsetof(struct m_key, ea), z, 6) == 0);
        }
        /* delete: len 0, no data */
        n = bcm_wsec_key_build(b, sizeof(b), 0, NULL, 0, 0, BCM_KEY_PRIMARY, bssid, 0, 0, 0);
        assert(n == BCM_WSEC_KEY_LEN && rd32(b + 4) == 0);
        /* refusals: too long, no room, data without length */
        assert(bcm_wsec_key_build(b, sizeof(b), 0, key, 33, 4, 0, NULL, 0, 0, 0) == 0);
        assert(bcm_wsec_key_build(b, BCM_WSEC_KEY_LEN - 1, 0, key, 16, 4, 0, NULL, 0, 0, 0) == 0);
        /* RSC from the WDI 8-byte little-endian PN */
        {
            static const uint8_t rsc[8] = {0x44, 0x33, 0x22, 0x11, 0x00, 0x00, 0, 0};
            uint32_t hi;
            uint16_t lo;
            bcm_rsc_split(rsc, 8, &hi, &lo);
            assert(hi == 0x00001122u && lo == 0x3344u);
            bcm_rsc_split(rsc, 3, &hi, &lo);
            assert(hi == 0 && lo == 0);   /* malformed: zero, never a partial read */
        }
    }

    /* RSN IE for WPA2-PSK, CCMP/CCMP, no MFP */
    {
        static const uint8_t want[22] = {0x30, 20, 1, 0, 0x00, 0x0f, 0xac, 4, 1, 0, 0x00, 0x0f, 0xac, 4,
                                         1, 0, 0x00, 0x0f, 0xac, 2, 0, 0};
        n = bcm_rsn_ie_psk_ccmp(b, sizeof(b));
        assert(n == 22 && memcmp(b, want, 22) == 0);
        assert(bcm_rsn_ie_psk_ccmp(b, 21) == 0);
    }
    /* RSN capabilities of a BSS IE: MFPR / MFPC (brcmfmac RSN_CAP_MFPR/MFPC) */
    {
        uint8_t ie[22];
        assert(bcm_rsn_ie_psk_ccmp(ie, sizeof(ie)) == 22);
        assert(bcm_rsn_mfp(ie, 22) == 0);
        ie[20] = 0x80;
        assert(bcm_rsn_mfp(ie, 22) == 1);       /* capable */
        ie[20] = 0xc0;
        assert(bcm_rsn_mfp(ie, 22) == 2);       /* required */
        assert(bcm_rsn_mfp(ie, 10) == -1);      /* truncated */
    }

    /* link classification: brcmfmac order linkup, linkdown, nonetwork */
    assert(bcm_link_class(BCM_E_SET_SSID, 0, 0) == BCM_LINK_UP);
    assert(bcm_link_class(BCM_E_SET_SSID, 1, 0) == BCM_LINK_NONET);
    assert(bcm_link_class(BCM_E_LINK, 0, 1) == BCM_LINK_OTHER);       /* link up flag: not linkup in brcmfmac (SET_SSID is) */
    assert(bcm_link_class(BCM_E_LINK, 0, 0) == BCM_LINK_DOWN);
    assert(bcm_link_class(BCM_E_LINK, 3, 0) == BCM_LINK_DOWN);        /* linkdown is tested before nonetwork */
    assert(bcm_link_class(BCM_E_LINK, 3, 1) == BCM_LINK_NONET);
    assert(bcm_link_class(BCM_E_DEAUTH, 0, 0) == BCM_LINK_DOWN);
    assert(bcm_link_class(BCM_E_DEAUTH_IND, 0, 0) == BCM_LINK_DOWN);
    assert(bcm_link_class(BCM_E_DISASSOC_IND, 0, 0) == BCM_LINK_DOWN);
    assert(bcm_link_class(BCM_E_ASSOC, 0, 0) == BCM_LINK_OTHER);
    assert(bcm_link_class(BCM_E_AUTH, 1, 0) == BCM_LINK_OTHER);

    /* assoc_info {req_len, resp_len}: clamps */
    {
        uint8_t ai[8];
        uint32_t rq, rs;
        ai[0] = 40; ai[1] = ai[2] = ai[3] = 0;
        ai[4] = 60; ai[5] = ai[6] = ai[7] = 0;
        assert(bcm_assoc_info_parse(ai, 8, 512, &rq, &rs) == 0 && rq == 40 && rs == 60);
        ai[4] = 0; ai[5] = 0x10;    /* 4096 > max */
        assert(bcm_assoc_info_parse(ai, 8, 512, &rq, &rs) == -1);
        assert(bcm_assoc_info_parse(ai, 7, 512, &rq, &rs) == -1);
    }

    /* EAPOL pending: increment on a 0x888E post, decrement on its TX status, never below 0 */
    {
        bcm_eapol_pend p;
        bcm_eapol_init(&p);
        assert(bcm_eapol_on_post(&p, 0x888e) == 1 && bcm_eapol_on_post(&p, 0x0800) == 0);
        assert(p.pending == 1 && p.posted == 1);
        bcm_eapol_on_done(&p, 1);
        assert(p.pending == 0 && p.done == 1);
        bcm_eapol_on_done(&p, 1);
        assert(p.pending == 0 && p.underflow == 1);
        bcm_eapol_on_done(&p, 0);
        assert(p.underflow == 1);
    }

    /* beacon fixed fields: with and without the MAC header */
    {
        uint8_t fr[24 + 12 + 4];
        uint16_t capv;
        const uint8_t *ies;
        size_t il;
        memset(fr, 0, sizeof(fr));
        fr[24 + 10] = 0x11; fr[24 + 11] = 0x04;      /* capability 0x0411 */
        fr[36] = 0; fr[37] = 2; fr[38] = 'a'; fr[39] = 'b';
        assert(bcm_beacon_fixed(fr, sizeof(fr), 1, &capv, &ies, &il) == 0 && capv == 0x0411 && ies == fr + 36 && il == 4);
        assert(bcm_beacon_fixed(fr + 24, sizeof(fr) - 24, 0, &capv, &ies, &il) == 0 && capv == 0x0411 && il == 4);
        assert(bcm_beacon_fixed(fr, 35, 1, &capv, &ies, &il) == -1);
        /* IEs only: no fixed fields; capability derived = ESS | privacy when an RSN IE is present */
        {
            static const uint8_t rsnies[6] = {0, 0, 0x30, 2, 1, 0};
            assert(bcm_beacon_fixed(rsnies, sizeof(rsnies), 2, &capv, &ies, &il) == 1 &&
                   capv == 0x0011 && ies == rsnies && il == 6);
            assert(bcm_beacon_fixed(rsnies, 2, 2, &capv, &ies, &il) == 1 && capv == 0x0001 && il == 2);
            assert(bcm_beacon_fixed(rsnies, 6, 3, &capv, &ies, &il) == -1);
        }
    }
    /* IE walk and PHY selection */
    {
        static const uint8_t ht[] = {1, 1, 0x82, 45, 2, 0, 0};
        static const uint8_t vht[] = {45, 1, 0, 191, 1, 0};
        static const uint8_t he[] = {45, 1, 0, 191, 1, 0, 255, 2, 35, 0};
        static const uint8_t bad[] = {1, 9, 0};
        assert(bcm_ie_find(ht, sizeof(ht), 45) == ht + 3 && bcm_ie_find(ht, sizeof(ht), 191) == NULL);
        assert(bcm_ie_find(bad, sizeof(bad), 1) == NULL);
        assert(bcm_phy_from_ies(ht, sizeof(ht), 0) == 7 && bcm_phy_from_ies(vht, sizeof(vht), 1) == 8);
        assert(bcm_phy_from_ies(he, sizeof(he), 1) == 10);
        assert(bcm_phy_from_ies(ht, 3, 0) == 6 && bcm_phy_from_ies(NULL, 0, 1) == 4);
    }
    /* PHY clamp to the advertised capabilities: an 802.11ax AP is reported as VHT (5 GHz) / HT (2.4 GHz) */
    assert(bcm_phy_clamp(10, 1) == 8 && bcm_phy_clamp(10, 0) == 7);
    assert(bcm_phy_clamp(8, 1) == 8 && bcm_phy_clamp(8, 0) == 7);
    assert(bcm_phy_clamp(4, 1) == 4 && bcm_phy_clamp(6, 0) == 6);
    /* association frame bodies */
    {
        static const uint8_t ie[4] = {0x30, 2, 1, 0};
        n = bcm_assoc_req_body(b, sizeof(b), 0x0411, 10, ie, 4);
        assert(n == 8 && rd16(b) == 0x0411 && rd16(b + 2) == 10 && memcmp(b + 4, ie, 4) == 0);
        n = bcm_assoc_resp_body(b, sizeof(b), 0x0411, 0, ie, 4);
        assert(n == 10 && rd16(b + 2) == 0 && memcmp(b + 6, ie, 4) == 0);
        assert(bcm_assoc_req_body(b, 7, 0, 0, ie, 4) == 0 && bcm_assoc_resp_body(b, 9, 0, 0, ie, 4) == 0);
    }
    /* key plan */
    {
        uint32_t idx, fl;
        /* 0.1.22.0: as brcmf_cfg80211_add_key -- `if (!ext_key) key->flags = BRCMF_PRIMARY_KEY`:
         * the pairwise (peer, ext) key 0, the group key PRIMARY */
        assert(bcm_key_plan(1, 1, 1, 0, 16, &idx, &fl) == 0 && idx == 0 && fl == 0);
        assert(bcm_key_plan(1, 1, 0, 0, 16, &idx, &fl) == -1);          /* pairwise needs the peer */
        assert(bcm_key_plan(1, 2, 0, 1, 16, &idx, &fl) == 0 && idx == 1 && fl == BCM_KEY_PRIMARY);
        assert(bcm_key_plan(1, 2, 0, 0, 16, &idx, &fl) == -1 && bcm_key_plan(1, 2, 0, 4, 16, &idx, &fl) == -1);
        assert(bcm_key_plan(0, 1, 1, 0, 16, &idx, &fl) == -1);          /* not CCMP */
        assert(bcm_key_plan(1, 1, 1, 0, 32, &idx, &fl) == -1);          /* not a CCMP-128 length */
        assert(bcm_key_plan(1, 3, 1, 0, 16, &idx, &fl) == -1);          /* other key types */
    }

    /* RX gate (0.1.12.0, bench review a): frames between link-up and the association
     * result are held, delivered only once Associated; never more than hold_max held */
    {
        assert(bcm_rx_gate(1, 0, 500, 16) == BCM_RX_DELIVER);
        assert(bcm_rx_gate(1, 1, 0, 16) == BCM_RX_DELIVER);
        assert(bcm_rx_gate(0, 1, 0, 16) == BCM_RX_HOLD);
        assert(bcm_rx_gate(0, 1, 15, 16) == BCM_RX_HOLD);
        assert(bcm_rx_gate(0, 1, 16, 16) == BCM_RX_DROP);
        assert(bcm_rx_gate(0, 0, 0, 16) == BCM_RX_DROP);
        /* ordering: link-up -> EAPOL 1 -> association result -> delivery */
        {
            int assoc = 0, early = 0, delivered = 0;
            uint32_t pending = 0;
            early = 1;                                           /* E_SET_SSID status 0 */
            if (bcm_rx_gate(assoc, early, pending, 16) == BCM_RX_HOLD)
                pending++;                                       /* message 1 arrives */
            assert(pending == 1 && !bcm_rx_may_indicate(assoc));
            assoc = 1;                                           /* after ASSOCIATION_RESULT */
            early = 0;
            if (bcm_rx_may_indicate(assoc)) {
                delivered += (int)pending;
                pending = 0;
            }
            assert(delivered == 1 && pending == 0);
        }
    }

    /* 0.1.17.0 (EXP2545): EAPOL-Key class from the key-information bits only */
    {
        uint8_t e[120];
#define EK(ki, kdl) (memset(e, 0, sizeof(e)), e[0] = 2, e[1] = 3, e[4] = 2, \
                     e[5] = (uint8_t)((ki) >> 8), e[6] = (uint8_t)(ki), e[98] = (uint8_t)(kdl))
        EK(0x008a, 0);  assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_M1);   /* pw|ack */
        EK(0x010a, 22); assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_M2);   /* pw|mic, RSN IE */
        EK(0x13ca, 56); assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_M3);   /* pw|ins|ack|mic|sec|encd */
        EK(0x030a, 0);  assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_M4);   /* pw|mic|secure */
        EK(0x010a, 0);  assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_M4);   /* no Secure, no key data */
        EK(0x1382, 32); assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_G1);   /* group: ack|mic|sec */
        EK(0x0302, 0);  assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_G2);
        EK(0x000a, 0);  assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_OTHER); /* pw, no ack, no mic */
        EK(0x010a, 22); assert(bcm_eapol_key_class(e, 98) == BCM_EK_M2);           /* short: no Secure = M2 */
        e[1] = 0;       assert(bcm_eapol_key_class(e, sizeof(e)) == BCM_EK_OTHER); /* EAP packet */
        assert(bcm_eapol_key_class(e, 6) == BCM_EK_NONE && bcm_eapol_key_class(NULL, 100) == BCM_EK_NONE);
#undef EK
    }
    /* M4 hold: a pairwise key that arrives after message 3 and before its message 4 was
     * posted is held; a key after M4 (or with no M3) is not */
    {
        bcm_hs h;
        bcm_hs_init(&h);
        assert(!bcm_hs_hold_pairwise(&h));
        bcm_hs_on_rx(&h, BCM_EK_M1);
        bcm_hs_on_tx(&h, BCM_EK_M2);
        assert(!bcm_hs_hold_pairwise(&h));
        bcm_hs_on_rx(&h, BCM_EK_M3);
        assert(bcm_hs_hold_pairwise(&h));                 /* key before M4: hold */
        bcm_hs_on_tx(&h, BCM_EK_M2);
        assert(bcm_hs_hold_pairwise(&h));                 /* only M4 releases */
        bcm_hs_on_tx(&h, BCM_EK_M4);
        assert(!bcm_hs_hold_pairwise(&h));                /* Windows' M4 first: no hold */
        bcm_hs_on_rx(&h, BCM_EK_M3);                      /* AP retry re-arms */
        assert(bcm_hs_hold_pairwise(&h));
        bcm_hs_on_rx(&h, BCM_EK_G1);                      /* group handshake: no pairwise hold */
        assert(!bcm_hs_hold_pairwise(&h));
        bcm_hs_on_rx(&h, BCM_EK_OTHER);                   /* not a key class: state unchanged */
        assert(!bcm_hs_hold_pairwise(&h));
    }
    /* trace: the first BCM_KTRACE_MAX events are kept, later ones only counted */
    {
        bcm_ktrace t;
        uint32_t i;
        bcm_ktrace_init(&t);
        for (i = 0; i < BCM_KTRACE_MAX + 3u; i++)
            bcm_ktrace_add(&t, BCM_KT_RX_EAPOL, BCM_EK_M1, (uint16_t)i, i * 10u);
        assert(t.n == BCM_KTRACE_MAX && t.dropped == 3u);
        assert(t.e[0].kind == BCM_KT_RX_EAPOL && t.e[0].cls == BCM_EK_M1 && t.e[5].aux == 5u && t.e[5].ms == 50u);
        assert(sizeof(bcm_ktrace_ent) == 8u);
    }
    /* wsec_key kind: delete (len 0), pairwise (peer ea), group */
    {
        uint8_t b[BCM_WSEC_KEY_LEN], key[16] = {1}, ea[6] = {2, 0, 0, 0, 0, 1};
        assert(bcm_wsec_key_build(b, sizeof(b), 0, key, 16, 4, 0, ea, 0, 0, 0) == BCM_WSEC_KEY_LEN);
        assert(bcm_wsec_key_kind(b, sizeof(b)) == BCM_KT_KEY_PAIRWISE);
        assert(bcm_wsec_key_build(b, sizeof(b), 1, key, 16, 4, 0, NULL, 0, 0, 0) == BCM_WSEC_KEY_LEN);
        assert(bcm_wsec_key_kind(b, sizeof(b)) == BCM_KT_KEY_GROUP);
        assert(bcm_wsec_key_build(b, sizeof(b), 0, NULL, 0, 0, 0, ea, 0, 0, 0) == BCM_WSEC_KEY_LEN);
        assert(bcm_wsec_key_kind(b, sizeof(b)) == BCM_KT_KEY_DELETE);
        assert(bcm_wsec_key_kind(b, 10) == 0);
    }

    /* 0.1.18.0 (EXP2547): firmware events in the trace, roam classes, BSS comparison,
     * brcmf_dongle_roam constants for an OS-controlled station (roamoff 1) */
    {
        const uint8_t joined[6] = {2, 0, 0, 0, 0, 1}, same[6] = {2, 0, 0, 0, 0, 1};
        const uint8_t other[6] = {2, 0, 0, 0, 0, 2}, zero[6] = {0};
        assert(bcm_bss_differs(same, joined) == 0 && bcm_bss_differs(other, joined) == 1);
        assert(bcm_bss_differs(zero, joined) == 0 && bcm_bss_differs(NULL, joined) == 0);
        assert(bcm_fw_event_aux(0, 15, 0) == 15u);
        assert(bcm_fw_event_aux(3, 0x1ff, 1) == (0x8000u | 0x0300u | 0xffu));   /* reason clipped */
        assert(bcm_fw_event_aux(0x99, 1, 0) == (0x1900u | 1u));                 /* status 7 bits */
        assert(bcm_event_is_roam(BCM_E_REASSOC) && bcm_event_is_roam(BCM_E_ROAM) &&
               bcm_event_is_roam(BCM_E_ROAM_PREP) && bcm_event_is_roam(BCM_E_ROAM_START));
        assert(!bcm_event_is_roam(BCM_E_LINK) && !bcm_event_is_roam(BCM_E_DEAUTH_IND));
        assert(BCM_E_ROAM == 19u && BCM_E_PRUNE == 23u && BCM_E_BCNLOST_MSG == 31u &&
               BCM_E_ROAM_PREP == 32u && BCM_E_ROAM_START == 37u && BCM_E_PSK_SUP == 46u);
        assert(BCM_ROAMOFF_BCN_TIMEOUT == 4u && BCM_ROAM_TRIGGER_LEVEL == -75 && BCM_ROAM_DELTA == 20 &&
               BCM_BAND_ALL == 3u && BCM_C_SET_ROAM_TRIGGER == 55u && BCM_C_SET_ROAM_DELTA == 57u);
        assert(BCM_KTRACE_MAX == 64u && BCM_KT_FW_EVENT == 12 && BCM_KT_CHANSPEC == 13);
    }

    /* 0.1.19.0 (EXP2549): BSS Transition bit (Extended Capabilities, bit 19 = octet 2 bit 3)
     * of our own association request IEs: 0 no IE, 1 clear, 2 set */
    {
        const uint8_t set[] = {0x30, 2, 1, 0, 127, 8, 0x04, 0x00, 0x08, 0x00, 0x01, 0x40, 0, 0x40};
        const uint8_t clr[] = {127, 8, 0x04, 0x00, 0x00, 0x00, 0x01, 0x40, 0, 0x40};
        const uint8_t shrt[] = {127, 2, 0x04, 0x00};
        const uint8_t none[] = {0x30, 2, 1, 0};
        assert(bcm_extcap_btm(set, sizeof(set)) == 2);
        assert(bcm_extcap_btm(clr, sizeof(clr)) == 1);
        assert(bcm_extcap_btm(shrt, sizeof(shrt)) == 1);    /* field shorter than octet 2: bit clear */
        assert(bcm_extcap_btm(none, sizeof(none)) == 0 && bcm_extcap_btm(NULL, 0) == 0);
    }

    /* 0.1.20.0 (EXP2551): reprioritise the host's BSS list as brcmfmac's default join_pref
     * (brcmf_c_set_joinpref_default: RSSI_DELTA +8 dB for 5 GHz, then RSSI); stable */
    {
        uint8_t ord[8];
        const int32_t r1[2] = {-55, -60};            /* 2.4 GHz first by RSSI (Windows' order) */
        const uint32_t b1[2] = {BCM_JB_2G, BCM_JB_5G};
        const int32_t r2[2] = {-50, -60};            /* 10 dB gap: 2.4 GHz stays first */
        const int32_t r3[3] = {-60, -52, -52};       /* ties keep the host order */
        const uint32_t b3[3] = {BCM_JB_2G, BCM_JB_5G, BCM_JB_5G};
        const uint32_t b4[2] = {BCM_JB_2G, BCM_JB_6G}; /* 6 GHz: no boost in the default */
        assert(bcm_join_order(r1, b1, 2, ord, sizeof(ord)) == 2 && ord[0] == 1 && ord[1] == 0);
        assert(bcm_join_order(r2, b1, 2, ord, sizeof(ord)) == 2 && ord[0] == 0 && ord[1] == 1);
        assert(bcm_join_order(r3, b3, 3, ord, sizeof(ord)) == 3 && ord[0] == 1 && ord[1] == 2 && ord[2] == 0);
        assert(bcm_join_order(r1, b4, 2, ord, sizeof(ord)) == 2 && ord[0] == 0 && ord[1] == 1);
        assert(bcm_join_order(r1, b1, 2, ord, 1) == 0);     /* order buffer too small */
        assert(BCM_JOINPREF_5G_BOOST == 8);
    }

    /* 0.1.21.0 (EXP2553/2554): teardown key deletes.  Every caller runs after the
     * disassociation, when the firmware has already dropped the peer and its pairwise key
     * (brcmf_link_down deletes no key); only the default/group slots 1..3 are cleared */
    {
        uint32_t sl[8];
        assert(bcm_teardown_key_slots(0, sl, 8) == 3 && sl[0] == 1 && sl[1] == 2 && sl[2] == 3);
        assert(bcm_teardown_key_slots(1, sl, 8) == 4 && sl[0] == BCM_KEY_SLOT_PEER && sl[1] == 1 && sl[3] == 3);
        assert(bcm_teardown_key_slots(0, sl, 2) == 0);
    }

    /* 0.1.23.0 (EXP2551: RX M1 at 94 ms, SET_SSID at 142 ms): the RX hold opens at the first
     * successful association event of the attempt, not only at SET_SSID */
    {
        assert(bcm_rx_hold_opens(BCM_E_ASSOC, 0, 0) && bcm_rx_hold_opens(BCM_E_REASSOC, 0, 0));
        assert(bcm_rx_hold_opens(BCM_E_LINK, 0, BCM_EVENT_MSG_LINK));
        assert(bcm_rx_hold_opens(BCM_E_SET_SSID, 0, 0));                  /* the old point stays */
        assert(!bcm_rx_hold_opens(BCM_E_ASSOC, 1, 0) && !bcm_rx_hold_opens(BCM_E_SET_SSID, 3, 0));
        assert(!bcm_rx_hold_opens(BCM_E_LINK, 0, 0));                      /* link down */
        assert(!bcm_rx_hold_opens(BCM_E_AUTH, 0, 0));                      /* not associated yet */
        assert(!bcm_rx_hold_opens(BCM_E_DEAUTH_IND, 0, 0));
    }

    /* 0.1.24.0 (EXP2545-2554: 4 x 1 s drain timeouts per teardown): the pending EAPOL count
     * is cleared on a drain timeout and at flow delete, as brcmfmac (core.c:1583, flowring
     * delete -> brcmf_txfinalize) */
    {
        bcm_eapol_pend e;
        bcm_eapol_init(&e);
        assert(bcm_eapol_on_post(&e, 0x888e) == 1 && e.pending == 1);
        bcm_eapol_reset(&e);
        assert(e.pending == 0 && e.resets == 1 && e.posted == 1);
        bcm_eapol_on_done(&e, 0);                 /* late status of a cleared slot: no-op */
        assert(e.pending == 0 && e.underflow == 0);
        bcm_eapol_reset(&e);
        assert(e.resets == 1);                    /* nothing pending: not counted */
    }

    /* 0.1.33.0: brcmf_c_set_joinpref_default bytes; variant step (apply / restore / none);
     * a firmware-initiated move counted as same or other BSS */
    {
        uint8_t jp[8], small[7];
        uint32_t written = 0;
        static const uint8_t want[8] = {4, 2, 8, 1, 1, 2, 0, 0};
        assert(bcm_join_pref_default(jp, sizeof jp) == 8 && memcmp(jp, want, 8) == 0);
        assert(bcm_join_pref_default(small, sizeof small) == 0);
        assert(bcm_var_step(0, &written) == BCM_VAR_NONE && written == 0);
        assert(bcm_var_step(1, &written) == BCM_VAR_APPLY && written == 1);
        assert(bcm_var_step(1, &written) == BCM_VAR_APPLY && written == 1);
        assert(bcm_var_step(0, &written) == BCM_VAR_RESTORE && written == 0);
        assert(bcm_var_step(0, &written) == BCM_VAR_NONE);
        assert(bcm_fw_move_class(BCM_E_ROAM, 0) == 1 && bcm_fw_move_class(BCM_E_REASSOC, 0) == 1);
        assert(bcm_fw_move_class(BCM_E_ROAM, 1) == 0);               /* failed: no move */
        assert(bcm_fw_move_class(BCM_E_ROAM_START, 0) == 2 && bcm_fw_move_class(BCM_E_ROAM_PREP, 0) == 2);
        assert(bcm_fw_move_class(BCM_E_LINK, 0) == 0);
    }

    /* review fix: which key counter a key operation increments (KeysAddFail = failed adds only) */
    {
        assert(bcm_key_outcome(1, 1) == BCM_KEYOUT_DEL);
        assert(bcm_key_outcome(1, 0) == BCM_KEYOUT_DEL);       /* a delete is never an add failure */
        assert(bcm_key_outcome(0, 1) == BCM_KEYOUT_ADD);
        assert(bcm_key_outcome(0, 0) == BCM_KEYOUT_ADD_FAIL);
    }

    /* queue (1): sta_info (brcmf_sta_info_le, natural layout) and the LINK_STATE_CHANGE rule */
    {
        uint8_t b[160];
        bcm_sta_info si;
        bcm_linkq lq;
        memset(b, 0, sizeof b);
        b[0] = 4; b[2] = 160;                          /* ver 4, len 160 */
        b[8] = 0x10; b[9] = 0x40;                      /* flags ASSOC | SCBSTATS */
        b[52] = 100; b[56] = 3; b[60] = 50; b[64] = 7; /* tx_pkts, tx_failures, rx_ucast, rx_mcast */
        b[68] = 0x40; b[69] = 0x9c;                    /* tx_rate 40000 kbps */
        b[72] = 0x20; b[73] = 0x4e;                    /* rx_rate 20000 kbps */
        b[76] = 45; b[80] = 2;                         /* decrypt ok / fail */
        b[84] = 110; b[88] = 60; b[92] = 10;           /* tx_tot, rx_tot, tx_mcast */
        b[144] = (uint8_t)(int8_t)-50; b[145] = (uint8_t)(int8_t)-60; /* rssi[0..1], [2..3] = 0 */
        assert(bcm_sta_info_parse(b, sizeof b, &si) == 0);
        assert(si.ver == 4 && si.assoc && si.stats);
        assert(si.tx_pkts == 100 && si.tx_failures == 3 && si.rx_ucast == 50 && si.rx_mcast == 7);
        assert(si.tx_kbps == 40000u && si.rx_kbps == 20000u && si.decrypt_ok == 45 && si.decrypt_fail == 2);
        assert(si.tx_tot == 110 && si.rx_tot == 60 && si.tx_mcast == 10);
        assert(si.has_rssi && si.rssi == -55);           /* mean of the non-zero chains */
        b[2] = 90;                                     /* len covers v3 only (v4 counters end at 96) */
        assert(bcm_sta_info_parse(b, sizeof b, &si) == 0 && !si.has_rssi && si.tx_tot == 0);
        assert(si.tx_pkts == 100);                     /* v3 fields still inside len */
        b[0] = 2;                                      /* ver < 3: no counters */
        assert(bcm_sta_info_parse(b, sizeof b, &si) == 0 && !si.stats && si.tx_kbps == 0);
        assert(bcm_sta_info_parse(b, 20, &si) != 0);   /* shorter than the fixed head */
        /* indicate: first sample, quality moved by more than 5, or a speed change >= 10 % */
        bcm_linkq_reset(&lq);
        assert(bcm_linkq_update(&lq, 70, 40000, 20000) == 1);
        assert(bcm_linkq_update(&lq, 74, 41000, 20500) == 0);   /* +4 q, < 10 % speed */
        assert(bcm_linkq_update(&lq, 76, 40000, 20000) == 1);   /* 76 - 70 = 6 > 5 */
        assert(lq.q == 76);
        assert(bcm_linkq_update(&lq, 76, 30000, 20000) == 1);   /* tx -25 % */
        assert(bcm_linkq_update(&lq, 76, 0, 0) == 0);           /* unknown speed: no change */
        assert(lq.tx == 30000 && lq.indicated == 3);
    }

    /* W6 R1: the O2 loop bound, at most BCM_O2_MAX actions per BCM_O2_WINDOW_MS */
    {
        bcm_o2 o;
        memset(&o, 0, sizeof o);
        assert(bcm_o2_allow(&o, 1000) == 1);
        assert(bcm_o2_allow(&o, 2000) == 1);
        assert(bcm_o2_allow(&o, 3000) == 1);
        assert(bcm_o2_allow(&o, 4000) == 0 && o.suppressed == 1);   /* 4th inside 5 min */
        assert(bcm_o2_allow(&o, 1000 + BCM_O2_WINDOW_MS) == 1);       /* the first one aged out */
        assert(o.allowed == 4);
    }

    printf("test_bcm_join: ok\n");
    return 0;
}
