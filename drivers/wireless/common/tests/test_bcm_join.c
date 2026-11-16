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

int main(void)
{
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

    /* W6 R2: ROAMING_NEEDED rule over the 2 s link samples */
    {
        bcm_roamneed r;
        memset(&r, 0, sizeof r);
        assert(bcm_roamneed_sample(&r, -80, 10, 0, 1000) == 0);      /* 1st low sample */
        assert(bcm_roamneed_sample(&r, -80, 10, 0, 3000) == 0);      /* 2nd */
        assert(bcm_roamneed_sample(&r, -80, 10, 0, 5000) == BCM_ROAMNEED_RSSI);
        assert(bcm_roamneed_sample(&r, -80, 10, 0, 7000) == 0);      /* rate limit 30 s */
        assert(bcm_roamneed_sample(&r, -60, 10, 0, 9000) == 0 && r.low_run == 0);
        /* TX failures: > 50 % of >= 20 frames over the last 3 samples */
        memset(&r, 0, sizeof r);
        assert(bcm_roamneed_sample(&r, -60, 8, 5, 1000) == 0);
        assert(bcm_roamneed_sample(&r, -60, 8, 5, 3000) == 0);       /* 16 frames: too few */
        assert(bcm_roamneed_sample(&r, -60, 8, 5, 5000) == BCM_ROAMNEED_TXFAIL);  /* 24, 15 failed */
        memset(&r, 0, sizeof r);
        assert(bcm_roamneed_sample(&r, -60, 10, 5, 1000) == 0);
        assert(bcm_roamneed_sample(&r, -60, 10, 5, 3000) == 0);
        assert(bcm_roamneed_sample(&r, -60, 10, 5, 5000) == 0);      /* exactly 50 %: no */
        /* after 30 s the rule may fire again */
        memset(&r, 0, sizeof r);
        r.low_run = 2;
        assert(bcm_roamneed_sample(&r, -90, 0, 0, 40000) == BCM_ROAMNEED_RSSI);
        r.low_run = 2;
        assert(bcm_roamneed_sample(&r, -90, 0, 0, 69999) == 0);
        r.low_run = 2;
        assert(bcm_roamneed_sample(&r, -90, 0, 0, 70000) == BCM_ROAMNEED_RSSI);
        assert(r.indicated == 2);
    }

    /* review fix: which key counter a key operation increments (KeysAddFail = failed adds only) */
    {
        assert(bcm_key_outcome(1, 1) == BCM_KEYOUT_DEL);
        assert(bcm_key_outcome(1, 0) == BCM_KEYOUT_DEL);       /* a delete is never an add failure */
        assert(bcm_key_outcome(0, 1) == BCM_KEYOUT_ADD);
        assert(bcm_key_outcome(0, 0) == BCM_KEYOUT_ADD_FAIL);
    }

    printf("test_bcm_join: ok\n");
    return 0;
}
