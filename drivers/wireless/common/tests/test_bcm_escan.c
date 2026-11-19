/* SPDX-License-Identifier: MIT */
/* Host test of bcm_escan.c.  The structure layouts below mirror brcmfmac fwil_types.h /
 * fweh.h (ISC, Broadcom + Asahi Linux) field for field; offsetof() on them proves the
 * byte offsets bcm_escan.c uses (natural alignment, as the firmware's own structures). */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_escan.h"
#include "../bcm_join.h"

struct ssid_le { uint32_t len; unsigned char ssid[32]; };
struct sp_v1 { struct ssid_le ssid; uint8_t bssid[6]; int8_t bss_type; uint8_t scan_type;
               uint32_t nprobes, active, passive, home, channel_num; uint16_t channel_list[]; };
struct sp_v2 { uint16_t version, length; struct ssid_le ssid; uint8_t bssid[6]; int8_t bss_type;
               uint8_t pad; uint32_t scan_type, nprobes, active, passive, home, channel_num;
               uint16_t channel_list[]; };
struct sp_v4 { uint16_t version, length; struct ssid_le ssid; uint8_t bssid[6]; int8_t bss_type;
               uint8_t ssid_type; uint32_t scan_type, scan_type_ext, nprobes, active, passive, home,
               channel_num; uint16_t channel_list[]; };
struct sp_v3 { uint16_t version, length; struct ssid_le ssid; uint8_t bssid[6]; int8_t bss_type;
               uint8_t ssid_type; uint32_t scan_type, nprobes, active, passive, home, channel_num;
               uint16_t channel_list[]; };
struct bss_info { uint32_t version, length; uint8_t bssid[6]; uint16_t beacon, cap; uint8_t ssid_len;
                  uint8_t ssid[32]; uint8_t bcnflags; struct { uint32_t count; uint8_t rates[16]; } rateset;
                  uint16_t chanspec, atim; uint8_t dtim, accessnet; uint16_t rssi; int8_t noise;
                  uint8_t n_cap, he_cap, load; uint32_t nbss_cap; uint8_t ctl_ch, r1[3];
                  uint16_t vrx, vtx; uint8_t flags, vht_cap, r2[2], basic_mcs[16];
                  uint16_t ie_offset; uint8_t r3[2]; uint32_t ie_length; uint16_t snr, m1, m2, m3; };

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8); }

static uint32_t t44_le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t t44_le32(const uint8_t *p) { return t44_le16(p) | t44_le16(p + 2) << 16; }

int main(void)
{
    uint8_t b[256];
    size_t n;

    /* layout proofs */
    assert(offsetof(struct sp_v1, scan_type) == 43 && offsetof(struct sp_v1, nprobes) == 44);
    assert(offsetof(struct sp_v1, channel_num) == 60 && offsetof(struct sp_v1, channel_list) == 64);
    assert(offsetof(struct sp_v2, scan_type) == 48 && offsetof(struct sp_v2, channel_list) == 72);
    assert(offsetof(struct sp_v4, nprobes) == 56 && offsetof(struct sp_v4, channel_list) == 76);
    assert(offsetof(struct bss_info, chanspec) == 72 && offsetof(struct bss_info, rssi) == 78);
    assert(offsetof(struct bss_info, ctl_ch) == 88 && offsetof(struct bss_info, ssid) == 19);
    assert(sizeof(struct bss_info) == BCM_BSS_INFO_LEN);

    /* v2 passive all-channel escan: header + 72 */
    n = bcm_escan_build(b, sizeof(b), 2);
    assert(n == 8 + 72);
    assert(rd32(b) == 2 && rd16(b + 4) == 1 && rd16(b + 6) == 0x1234);
    assert(rd16(b + 8) == 2 && rd16(b + 10) == 72);
    assert(b[8 + 40] == 0xff && b[8 + 45] == 0xff && b[8 + 46] == 2);
    assert(rd32(b + 8 + 48) == 1 && rd32(b + 8 + 52) == 0xffffffffu && rd32(b + 8 + 64) == 0xffffffffu);
    assert(rd32(b + 8 + 68) == 0 && rd32(b + 8 + 4) == 0);
    /* v1: no version/length, u8 scan type */
    n = bcm_escan_build(b, sizeof(b), 1);
    assert(n == 8 + 64 && b[8 + 43] == 1 && b[8 + 42] == 2 && rd32(b + 8 + 44) == 0xffffffffu);
    /* v4: scan_type_ext stays 0 */
    n = bcm_escan_build(b, sizeof(b), 4);
    assert(n == 8 + 76 && rd16(b + 10) == 76 && rd32(b + 8 + 52) == 0 && rd32(b + 8 + 56) == 0xffffffffu);
    assert(bcm_escan_build(b, sizeof(b), 5) == 0 && bcm_escan_build(b, 40, 2) == 0);

    /* event masks */
    {
        static const uint32_t ev[2] = {BCM_E_IF, BCM_E_ESCAN_RESULT};
        n = bcm_event_mask_build(b, sizeof(b), 1, ev, 2);
        assert(n == 4 + 27 && b[0] == 1 && b[1] == 3 && b[2] == 27 && b[3] == 0);
        assert(b[4 + 6] == 0x40 && b[4 + 8] == 0x20); /* 54 = byte 6 bit 6; 69 = byte 8 bit 5 */
        n = bcm_event_mask_build(b, sizeof(b), 0, ev, 2);
        assert(n == 27 && b[6] == 0x40 && b[8] == 0x20);
    }

    /* event + escan result */
    {
        uint8_t e[BCM_EVENT_HDR_LEN + 200];
        bcm_event ev;
        bcm_bss bss;
        uint8_t *d = e + BCM_EVENT_HDR_LEN, *bi = d + 12;
        uint32_t buflen = 12 + BCM_BSS_INFO_LEN + 4; /* 4 bytes of IEs */
        memset(e, 0, sizeof(e));
        e[12] = 0x88; e[13] = 0x6c;
        e[19] = 0x00; e[20] = 0x10; e[21] = 0x18; e[23] = 1;
        e[31] = 69; e[35] = 8; /* PARTIAL */
        e[46] = (uint8_t)(buflen >> 8); e[47] = (uint8_t)buflen;
        d[0] = (uint8_t)buflen; d[1] = (uint8_t)(buflen >> 8); d[10] = 1;
        bi[4] = (uint8_t)(buflen - 12); bi[5] = (uint8_t)((buflen - 12) >> 8);
        memcpy(bi + 8, "\x02\x11\x22\x33\x44\x55", 6);
        bi[18] = 4; memcpy(bi + 19, "test", 4);
        bi[72] = 36; bi[73] = 0xd0;           /* 5 GHz, 20 MHz, ch 36 (D11AC 0xd024) */
        bi[78] = 0xc4; bi[79] = 0xff;         /* -60 dBm */
        assert(bcm_event_parse(e, BCM_EVENT_HDR_LEN + buflen, &ev) == 0);
        assert(ev.event_type == 69 && ev.status == 8 && ev.datalen == buflen && ev.ethertype == 0x886c);
        assert(ev.flags == 0);
        e[27] = 0x01;                         /* brcmf_event_msg.flags (be16 at 26) = LINK */
        assert(bcm_event_parse(e, BCM_EVENT_HDR_LEN + buflen, &ev) == 0 && ev.flags == 1);
        e[26] = 0x80;
        assert(bcm_event_parse(e, BCM_EVENT_HDR_LEN + buflen, &ev) == 0 && ev.flags == 0x8001);
        e[26] = 0; e[27] = 0;
        /* 0.1.18.0: brcmf_event_msg.addr at 48 (pointer into the event; compared, never kept) */
        e[48] = 0x02; e[53] = 0x07;
        assert(bcm_event_parse(e, BCM_EVENT_HDR_LEN + buflen, &ev) == 0 && ev.addr == e + 48);
        assert(bcm_escan_result_parse(ev.data, ev.datalen, &bss) == 0);
        assert(bss.channel == 36 && bss.band == BCM_BAND_5G && bss.rssi == -60 && bss.ssid_len == 4);
        bi[88] = 40;                           /* ctl_ch wins */
        assert(bcm_escan_result_parse(ev.data, ev.datalen, &bss) == 0 && bss.channel == 40);
        bi[73] = 0x10; bi[72] = 6; bi[88] = 0;  /* 2.4 GHz ch 6 */
        assert(bcm_escan_result_parse(ev.data, ev.datalen, &bss) == 0 && bss.band == BCM_BAND_2G && bss.channel == 6);
        /* brcmfmac rejections, each named by its own rule code (EXP2523 per-rule counters) */
        {
            bcm_escan_shape sh;
            d[10] = 2;
            assert(bcm_escan_result_parse(ev.data, ev.datalen, &bss) == BCM_RESPARSE_COUNT);
            bcm_escan_result_shape(ev.data, ev.datalen, &sh);
            assert(sh.have == 3 && sh.bss_count == 2 && sh.buflen == buflen && sh.bilen == buflen - 12);
            d[10] = 1; bi[4]++;
            assert(bcm_escan_result_parse(ev.data, ev.datalen, &bss) == BCM_RESPARSE_BILEN);
            bi[4]--;
            assert(bcm_escan_result_parse(ev.data, buflen - 1, &bss) == BCM_RESPARSE_BUFLEN);
            assert(bcm_escan_result_parse(ev.data, 12 + BCM_BSS_INFO_LEN - 1, &bss) == BCM_RESPARSE_SHORT);
            assert(bcm_escan_result_parse(NULL, 500, &bss) == BCM_RESPARSE_SHORT);
            d[0] = 8; d[1] = 0; /* buflen below fixed + bss_info */
            assert(bcm_escan_result_parse(ev.data, ev.datalen, &bss) == BCM_RESPARSE_BUFLEN);
            d[0] = (uint8_t)buflen; d[1] = (uint8_t)(buflen >> 8);
            bcm_escan_result_shape(ev.data, 6, &sh);
            assert(sh.have == 1 && sh.buflen == buflen && sh.bss_count == 0);
            bcm_escan_result_shape(ev.data, 12, &sh);
            assert(sh.have == 2 && sh.bss_count == 1 && sh.bilen == 0);
            bcm_escan_result_shape(NULL, 100, &sh);
            assert(sh.have == 0);
        }
        e[20] = 0x11;
        assert(bcm_event_parse(e, sizeof(e), &ev) == BCM_EVPARSE_OUI);
        e[20] = 0x10; e[23] = 2; /* usr_subtype 2 */
        assert(bcm_event_parse(e, sizeof(e), &ev) == BCM_EVPARSE_OUI);
        e[23] = 1;
        assert(bcm_event_parse(e, BCM_EVENT_HDR_LEN + buflen - 1, &ev) == BCM_EVPARSE_DATALEN);
        assert(bcm_event_parse(e, BCM_EVENT_HDR_LEN - 1, &ev) == BCM_EVPARSE_SHORT);
    }
    /* W2: fixed fields, IE range and the 802.11 beacon frame built for WDI BSS entries */
    assert(offsetof(struct bss_info, beacon) == 14 && offsetof(struct bss_info, cap) == 16);
    assert(offsetof(struct bss_info, ie_offset) == 116 && offsetof(struct bss_info, ie_length) == 120);
    {
        uint8_t d[12 + BCM_BSS_INFO_LEN + 16], *bi = d + 12, f[256];
        static const uint8_t ies[9] = {0, 4, 't', 'e', 's', 't', 3, 1, 36};
        uint32_t buflen = 12 + BCM_BSS_INFO_LEN + sizeof(ies);
        bcm_bss bss;
        size_t fl;
        memset(d, 0, sizeof(d));
        d[0] = (uint8_t)buflen; d[10] = 1;
        bi[4] = (uint8_t)(buflen - 12);
        memcpy(bi + 8, "\x02\x11\x22\x33\x44\x55", 6);
        bi[14] = 100; bi[16] = 0x31; bi[17] = 0x04;      /* beacon 100 TU, cap 0x0431 */
        bi[18] = 4; memcpy(bi + 19, "test", 4);
        bi[72] = 36; bi[73] = 0xd0; bi[78] = 0xc4; bi[79] = 0xff;
        bi[116] = BCM_BSS_INFO_LEN;                     /* IEs right after the fixed part */
        bi[120] = sizeof(ies);
        memcpy(bi + BCM_BSS_INFO_LEN, ies, sizeof(ies));
        assert(bcm_escan_result_parse(d, buflen, &bss) == 0);
        assert(bss.beacon_period == 100 && bss.capability == 0x0431);
        assert(bss.ie_valid && bss.ie_off == BCM_BSS_INFO_LEN && bss.ie_len == sizeof(ies));
        /* full frame: FC beacon, broadcast DA, SA = BSSID = bss, then fixed fields + IEs */
        fl = bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), 1);
        assert(fl == 24 + 12 + sizeof(ies));
        assert(f[0] == 0x80 && f[1] == 0 && f[4] == 0xff && f[9] == 0xff);
        assert(memcmp(f + 10, "\x02\x11\x22\x33\x44\x55", 6) == 0 && memcmp(f + 16, f + 10, 6) == 0);
        assert(f[24 + 8] == 100 && f[24 + 10] == 0x31 && f[24 + 11] == 0x04);
        assert(memcmp(f + 36, ies, sizeof(ies)) == 0);
        /* body only */
        fl = bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), 0);
        assert(fl == 12 + sizeof(ies) && f[8] == 100 && memcmp(f + 12, ies, sizeof(ies)) == 0);
        /* IEs only (WlanBeaconHeader 2) */
        fl = bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), BCM_BEACON_IES);
        assert(fl == sizeof(ies) && memcmp(f, ies, sizeof(ies)) == 0);
        assert(bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), 3) == 0);
        /* each form, parsed the way its interpretation reads it, yields the SSID "test";
         * the body form read as IEs only yields a zero-length SSID (the 'Hidden' symptom) */
        {
            static const int forms[3] = {BCM_BEACON_BODY, BCM_BEACON_FULL, BCM_BEACON_IES};
            const uint8_t *ie, *ssid;
            size_t il, k;
            uint16_t capv;
            for (k = 0; k < 3; k++) {
                fl = bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), forms[k]);
                assert(bcm_beacon_fixed(f, fl, forms[k], &capv, &ie, &il) >= 0);
                ssid = bcm_ie_find(ie, il, 0);
                assert(ssid && ssid[1] == 4 && memcmp(ssid + 2, "test", 4) == 0);
            }
            fl = bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), BCM_BEACON_BODY);
            ssid = bcm_ie_find(f, fl, 0);
            assert(ssid == f && ssid[1] == 0);
        }
        /* IE range outside the record: the result still counts, but no frame is built */
        bi[120] = 200;
        assert(bcm_escan_result_parse(d, buflen, &bss) == 0 && !bss.ie_valid && bss.ie_len == 0);
        assert(bcm_bss_beacon_frame(d, buflen, &bss, f, sizeof(f), 1) == 0);
        bi[120] = sizeof(ies);
        assert(bcm_escan_result_parse(d, buflen, &bss) == 0);
        assert(bcm_bss_beacon_frame(d, buflen, &bss, f, 20, 1) == 0);
        /* link quality mapping (common 2 x (RSSI + 100), clamped) */
        assert(bcm_rssi_to_quality(-60) == 80 && bcm_rssi_to_quality(-20) == 100 && bcm_rssi_to_quality(-110) == 0);
    }
    /* scan abort (brcmf_notify_escan_complete fw_abort): BRCMF_C_SCAN with the request-less
     * scan params - defaults, channel_num 1, channel_list[0] = 0xffff.  Length for EVERY
     * version = offsetof(params, channel_list) + sizeof(u16): scan_param.c v2/v3/v4 add the
     * u16; the local v1 path omits it and the firmware rejected that length (EXP2523:
     * WlanAbortScanFw -14 BCME_BUFTOOSHORT), so v1 follows the same expression. */
    {
        uint8_t a[128];
        size_t al = bcm_scan_abort_build(a, sizeof(a), 1);
        assert(al == offsetof(struct sp_v1, channel_list) + sizeof(uint16_t));
        assert(al == 66 && a[42] == 2 && a[36] == 0xff && rd32(a + 44) == 0xffffffffu);
        assert(rd32(a + offsetof(struct sp_v1, channel_num)) == 1 && a[43] == 0);
        assert(rd16(a + offsetof(struct sp_v1, channel_list)) == 0xffff);
        al = bcm_scan_abort_build(a, sizeof(a), 2);
        assert(al == offsetof(struct sp_v2, channel_list) + sizeof(uint16_t));
        assert(rd16(a) == 2 && rd16(a + 2) == al);
        assert(rd32(a + offsetof(struct sp_v2, channel_num)) == 1 && rd16(a + offsetof(struct sp_v2, channel_list)) == 0xffff);
        al = bcm_scan_abort_build(a, sizeof(a), 3);
        assert(al == offsetof(struct sp_v3, channel_list) + sizeof(uint16_t));
        assert(rd16(a) == 3 && rd16(a + 2) == al);
        assert(rd32(a + offsetof(struct sp_v3, channel_num)) == 1 && rd16(a + offsetof(struct sp_v3, channel_list)) == 0xffff);
        al = bcm_scan_abort_build(a, sizeof(a), 4);
        assert(al == offsetof(struct sp_v4, channel_list) + sizeof(uint16_t));
        assert(rd16(a) == 4 && rd16(a + 2) == al);
        assert(rd32(a + offsetof(struct sp_v4, channel_num)) == 1 && rd16(a + offsetof(struct sp_v4, channel_list)) == 0xffff);
        assert(bcm_scan_abort_build(a, 65, 1) == 0 && bcm_scan_abort_build(a, 66, 1) == 66);
        assert(bcm_scan_abort_build(a, sizeof(a), 5) == 0 && bcm_scan_abort_build(a, sizeof(a), 0) == 0);
    }
    /* W2 rev 4 (EXP2524): unique sync_id per scan, stale events dropped */
    {
        bcm_scan_sm sm;
        uint8_t ev[12];
        uint32_t id;
        uint16_t a, b, c;
        uint8_t prm[8 + 80];
        memset(ev, 0, sizeof(ev));
        bcm_scan_sm_init(&sm);
        /* escan params carry the armed id at offset 6 (brcmf_escan_params_le.sync_id) */
        a = bcm_scan_sm_arm(&sm);
        assert(a == 0x8001 && sm.cur == a);
        assert(bcm_escan_build_id(prm, sizeof(prm), 2, a) == 8 + 72 && rd16(prm + 6) == a);
        assert(bcm_escan_build(prm, sizeof(prm), 2) == 8 + 72 && rd16(prm + 6) == 0x1234);
#define SETID(x) (ev[8] = (uint8_t)(x), ev[9] = (uint8_t)((x) >> 8))
        SETID(a);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_PARTIAL && id == a);
        /* abort while running: the firmware's ABORT final for the current id ends it */
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_ABORT, ev, 12, &id) == BCM_SCAN_EV_END && sm.abort_ends == 1);
        bcm_scan_sm_disarm(&sm);
        /* late events of the aborted scan while idle: counted, never acted on */
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 12, &id) == BCM_SCAN_EV_IDLE);
        assert(sm.idle_final == 1 && sm.idle_last_id == a && sm.idle_last_status == 0);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_IDLE && sm.idle_partial == 1);
        /* abort then immediate scan: a late final / partial of the old id is dropped */
        b = bcm_scan_sm_arm(&sm);
        assert(b == 0x8002 && b != a);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 12, &id) == BCM_SCAN_EV_STALE && id == a);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_STALE && sm.stale == 2);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_ABORT, ev, 12, &id) == BCM_SCAN_EV_STALE && sm.abort_ends == 1);
        SETID(b);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_PARTIAL);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 12, &id) == BCM_SCAN_EV_END && id == b);
        /* no id (short data) or an id never issued: accepted and counted, never dropped */
        c = bcm_scan_sm_arm(&sm);        /* arm without disarm: b becomes an earlier id */
        assert(c == 0x8003 && sm.recent[1] == b);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 9, &id) == BCM_SCAN_EV_END && id == 0xffffffffu && sm.noid == 1);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, NULL, 0, &id) == BCM_SCAN_EV_PARTIAL && sm.noid == 2);
        SETID(0x1234);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 12, &id) == BCM_SCAN_EV_END && sm.unknown == 1);
        SETID(0);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_PARTIAL && sm.unknown == 2);
        SETID(b);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_STALE);
        /* only the last BCM_SCAN_RECENT ids are remembered; ids wrap within 0x8001..0xffff */
        bcm_scan_sm_disarm(&sm);
        for (unsigned k = 0; k < 4; k++) {
            (void)bcm_scan_sm_arm(&sm);
            bcm_scan_sm_disarm(&sm);
        }
        (void)bcm_scan_sm_arm(&sm);
        SETID(a);
        assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_PARTIAL);
        sm.seq = 0x7fff;
        bcm_scan_sm_disarm(&sm);
        assert(bcm_scan_sm_arm(&sm) == 0x8000);
        assert(bcm_scan_sm_arm(&sm) == 0x8001);
        /* W2 rev 5: host-side abort - dropped before the firmware abort; late events of
         * the aborted id are idle-counted, then stale once the next scan is armed */
        {
            uint16_t x, y;
            bcm_scan_sm_init(&sm);
            assert(bcm_scan_sm_abort(&sm) == 0 && sm.host_aborts == 0);   /* nothing armed */
            x = bcm_scan_sm_arm(&sm);
            assert(bcm_scan_sm_abort(&sm) == x && sm.cur == 0 && sm.host_aborts == 1);
            SETID(x);
            assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_ABORT, ev, 12, &id) == BCM_SCAN_EV_IDLE);
            assert(sm.idle_final == 1 && sm.idle_last_id == x && sm.idle_last_status == 4 && sm.abort_ends == 0);
            y = bcm_scan_sm_arm(&sm);                                     /* immediate rescan */
            assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 12, &id) == BCM_SCAN_EV_STALE);
            assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_STALE && sm.stale == 2);
            SETID(y);
            assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_PARTIAL, ev, 12, &id) == BCM_SCAN_EV_PARTIAL);
            assert(bcm_scan_sm_event(&sm, BCM_E_STATUS_SUCCESS, ev, 12, &id) == BCM_SCAN_EV_END);
            assert(bcm_scan_sm_abort(&sm) == y && sm.host_aborts == 2);    /* abort after its end: harmless */
        }
        /* rev 6: abort -> next escan timing (EXP2526 ring [9] read "none" after an abort) */
        {
            uint64_t since = 0;
            bcm_scan_sm_init(&sm);
            assert(bcm_scan_sm_take_abort(&sm, 100, &since) == 0);
            (void)bcm_scan_sm_arm(&sm);
            (void)bcm_scan_sm_abort(&sm);
            bcm_scan_sm_note_abort(&sm, 1000);
            (void)bcm_scan_sm_arm(&sm);                      /* arm does not consume it */
            assert(bcm_scan_sm_take_abort(&sm, 1750, &since) == 1 && since == 750);
            assert(sm.abort_notes == 1 && sm.abort_taken == 1);
            assert(bcm_scan_sm_take_abort(&sm, 1800, &since) == 0);   /* consumed once */
            bcm_scan_sm_note_abort(&sm, 2000);
            assert(bcm_scan_sm_take_abort(&sm, 1999, &since) == 1 && since == 0);  /* clock skew clamps */
        }
        /* EXP2526/2527 ring [9]: note -> take -> store with the bus's real types: QPC values
         * as int64 (LARGE_INTEGER.QuadPart), 32-bit ring cell, ARM64 QPC 24 MHz / 10 MHz */
        {
            static const int64_t freqs[3] = {24000000, 10000000, 1000000000};
            uint32_t ring9;
            for (unsigned fi = 0; fi < 3; fi++) {
                int64_t f = freqs[fi], t_abort = 0x00001234567890abLL;
                bcm_scan_sm_init(&sm);
                ring9 = bcm_scan_sm_take_abort_ms(&sm, t_abort, f);      /* scan 1 start: none */
                assert(ring9 == 0xffffffffu);
                (void)bcm_scan_sm_arm(&sm);
                (void)bcm_scan_sm_abort(&sm);
                bcm_scan_sm_note_abort(&sm, (uint64_t)t_abort);          /* abort at 1 ms */
                bcm_scan_sm_disarm(&sm);
                ring9 = bcm_scan_sm_take_abort_ms(&sm, t_abort + f * 3 / 2, f);  /* scan 2 starts 1.5 s later */
                assert(ring9 == 1500u);
                assert(sm.abort_notes == 1 && sm.abort_taken == 1);
                assert(bcm_scan_sm_take_abort_ms(&sm, t_abort + f * 5, f) == 0xffffffffu); /* scan 3: none */
            }
            /* near the top of the QPC range: no overflow in the conversion */
            bcm_scan_sm_init(&sm);
            bcm_scan_sm_note_abort(&sm, (uint64_t)0x0000000100000000LL);   /* ~1e11 s later: clamps */
            assert(bcm_scan_sm_take_abort_ms(&sm, 0x7fffffff00000000LL, 24000000) == 0xfffffffeu);
            bcm_scan_sm_note_abort(&sm, (uint64_t)0x7ffffff000000000LL);
            assert(bcm_scan_sm_take_abort_ms(&sm, 0x7ffffff000000000LL + 24000000LL * 7, 24000000) == 7000u);
            /* a real value is never the sentinel; freq 0 and negative now handled */
            bcm_scan_sm_note_abort(&sm, 5);
            assert(bcm_scan_sm_take_abort_ms(&sm, 6, 0) == 0xffffffffu && sm.abort_pending == 0);
            bcm_scan_sm_note_abort(&sm, 5);
            assert(bcm_scan_sm_take_abort_ms(&sm, -1, 24000000) == 0u);
        }
#undef SETID
    }
    /* W3: active form (brcmfmac v1..v4 with one wildcard SSID, no channels) */
    {
        static const uint32_t end[5] = {0, 64, 72, 72, 76}, st[5] = {0, 43, 48, 48, 48}, cn[5] = {0, 60, 68, 68, 72};
        uint8_t ap[256], pp[256];
        uint32_t v;
        for (v = 1; v <= 4; v++) {
            size_t an, pn = bcm_escan_build_id(pp, sizeof(pp), v, 0x8001);
            memset(ap, 0xa5, sizeof(ap));
            an = bcm_escan_build_active_id(ap, sizeof(ap), v, 0x8001);
            assert(pn == 8 + end[v] && an == pn + 36);
            /* scan type ACTIVE, nssid 1, no channels */
            if (v == 1)
                assert(ap[8 + st[v]] == 0);
            else
                assert(rd32(ap + 8 + st[v]) == 0 && rd16(ap + 10) == end[v] + 36 && rd16(ap + 8) == v);
            assert(rd32(ap + 8 + cn[v]) == (1u << 16));
            /* zero-length SSID right after the channel list */
            {
                unsigned z;
                for (z = 0; z < 36; z++)
                    assert(ap[8 + end[v] + z] == 0);
            }
            /* every other byte equals the passive form (bssid, bss_type, -1 times, sync id) */
            {
                unsigned z;
                for (z = 0; z < pn; z++) {
                    int skip = (z >= 8 + st[v] && z < 8 + st[v] + (v == 1 ? 1u : 4u)) ||
                               (z >= 8 + cn[v] && z < 8 + cn[v] + 4) || (v >= 2 && z >= 10 && z < 12);
                    if (!skip)
                        assert(ap[z] == pp[z]);
                }
            }
            assert(bcm_escan_build_active_id(ap, an - 1, v, 1) == 0);
        }
        assert(bcm_escan_build_active_id(ap, sizeof(ap), 5, 1) == 0);
        assert(bcm_escan_build_active_id(NULL, sizeof(ap), 2, 1) == 0);
    }
    /* 0.1.28.0: the explicit channel list, as cfg80211 always passes one to brcmfmac
     * (brcmf_scan_param_get_prepped_struct_v1..v4): chanspecs at channel_list, the SSID
     * array at roundup(offsetof(channel_list) + 2n, 4), channel_num = nssid << 16 | n,
     * v2+ length = offsetof(channel_list) + roundup(2n, 4) + 36 * nssid */
    {
        static const uint32_t end[5] = {0, 64, 72, 72, 76}, cn[5] = {0, 60, 68, 68, 72};
        static const uint16_t cs[3] = {0x1001, 0x1006, 0xd024};
        uint8_t lp[512], ap[256], pp[256];
        uint32_t v;
        for (v = 1; v <= 4; v++) {
            size_t ln, an, pn;
            uint32_t ro = (3u * 2u + 3u) & ~3u;      /* roundup(6, 4) = 8 */
            /* n = 0 equals the existing forms byte for byte */
            an = bcm_escan_build_active_id(ap, sizeof(ap), v, 0x8002);
            ln = bcm_escan_build_list(lp, sizeof(lp), v, 0x8002, 1, NULL, 0);
            assert(ln == an && memcmp(lp, ap, an) == 0);
            pn = bcm_escan_build_id(pp, sizeof(pp), v, 0x8002);
            ln = bcm_escan_build_list(lp, sizeof(lp), v, 0x8002, 0, NULL, 0);
            assert(ln == pn && memcmp(lp, pp, pn) == 0);
            /* active with 3 channels */
            memset(lp, 0xa5, sizeof(lp));
            ln = bcm_escan_build_list(lp, sizeof(lp), v, 0x8002, 1, cs, 3);
            assert(ln == 8 + end[v] + ro + 36);
            assert(rd16(lp + 8 + end[v]) == 0x1001 && rd16(lp + 8 + end[v] + 4) == 0xd024);
            assert(rd16(lp + 8 + end[v] + 6) == 0);                  /* pad */
            assert(rd32(lp + 8 + cn[v]) == (1u << 16 | 3u));
            if (v >= 2)
                assert(rd16(lp + 10) == end[v] + ro + 36);
            {
                unsigned z;
                for (z = 0; z < 36; z++)
                    assert(lp[8 + end[v] + ro + z] == 0);
            }
            /* passive with 3 channels: no SSID array */
            ln = bcm_escan_build_list(lp, sizeof(lp), v, 0x8002, 0, cs, 3);
            assert(ln == 8 + end[v] + ro && rd32(lp + 8 + cn[v]) == 3u);
            assert(bcm_escan_build_list(lp, 8 + end[v] + ro + 35, v, 1, 1, cs, 3) == 0);
        }
        assert(bcm_escan_build_list(lp, sizeof(lp), 2, 1, 1, cs, 0x10000u) == 0);   /* count mask */
    }
    /* 0.1.41.0: the macOS event set and event_msgs_ext form */
    {
        uint8_t m[80];
        uint32_t i, j, bad = 300;
        assert(BCM_EVENT_MASK_MAC_N == 56u);
        for (i = 0; i < BCM_EVENT_MASK_MAC_N; i++)
            for (j = i + 1; j < BCM_EVENT_MASK_MAC_N; j++)
                assert(bcm_event_mask_mac[i] != bcm_event_mask_mac[j]);
        assert(bcm_event_mask_build_mac(m, sizeof(m), bcm_event_mask_mac, BCM_EVENT_MASK_MAC_N) == 68u);
        assert(m[0] == 1 && m[1] == 3 && m[2] == 33 && m[3] == 0);
        assert(m[4 + 0] & 1u);                    /* SET_SSID 0 */
        assert(m[4 + 220 / 8] & (1u << (220 % 8)));
        assert(!(m[4 + 5 / 8] & (1u << 5)));      /* DEAUTH 5: not in the macOS set */
        for (i = 4u + 28u; i < 68u; i++)
            assert(m[i] == 0);
        assert(bcm_event_mask_build_mac(m, 67, bcm_event_mask_mac, 1) == 0);
        assert(bcm_event_mask_build_mac(m, sizeof(m), &bad, 1) == 0);
    }

    /* 0.1.42.0: scan iovar records and the ScanHomeAwayMs key */
    {
        uint32_t r[2];
        assert(strcmp(bcm_scanvar_names[0], "scan_home_away_time") == 0);
        assert(strcmp(bcm_scanvar_names[BCM_SCANVAR_N - 1], "ocl_enable") == 0);
        bcm_scanvar_record(r, 1, 0, 1, 45);
        assert(r[0] == 45 && r[1] == 0);
        bcm_scanvar_record(r, 1, -23, 1, 45);
        assert(r[0] == 0xffffffffu && r[1] == 0xffffffe9u);
        bcm_scanvar_record(r, 0, 0, 1, 45);
        assert(r[0] == 0xffffffffu && r[1] == BCM_SCANVAR_ST_BUS);
        bcm_scanvar_record(r, 1, 0, 0, 45);
        assert(r[0] == 0xffffffffu && r[1] == BCM_SCANVAR_ST_SHORT);
        assert(bcm_scan_home_away_key(0) == 0);
        assert(bcm_scan_home_away_key(40) == 40);
        assert(bcm_scan_home_away_key(1000) == 1000);
        assert(bcm_scan_home_away_key(1001) == 0);
        assert(bcm_scan_home_away_key(0xffffffffu) == 0);
    }

    /* 0.1.44.0: macOS escan times and LOW_PRIO patched into a built request */
    {
        uint8_t q[8 + 76 + 64];
        uint16_t cs[2] = {0x1001, 0xd024};
        size_t n1 = bcm_escan_build_list(q, sizeof(q), 1, 7, 1, cs, 2);
        assert(n1 && bcm_escan_fixed_len(1) == 8u + 64u && bcm_escan_fixed_len(3) == 8u + 72u);
        assert(bcm_escan_fixed_len(0) == 0 && bcm_escan_fixed_len(5) == 0);
        /* v1: nprobes 44, active 48, passive 52, home 56 (params offsets), scan_type u8 at 43 */
        assert(t44_le32(q + 8 + 48) == 0xffffffffu && t44_le32(q + 8 + 56) == 0xffffffffu);
        assert(bcm_escan_patch(q, n1, 1, 20, 110, 45, 0) == 0);
        assert(t44_le32(q + 8 + 44) == 0xffffffffu);                 /* nprobes untouched */
        assert(t44_le32(q + 8 + 48) == 20 && t44_le32(q + 8 + 52) == 110 && t44_le32(q + 8 + 56) == 45);
        assert(q[8 + 43] == BCM_SCANTYPE_ACTIVE);
        assert(t44_le16(q + 8 + 64) == 0x1001);                      /* channel list untouched */
        assert(bcm_escan_patch(q, n1, 1, 0, 0, 0, BCM_SCANFLAG_LOW_PRIO) == 0);
        assert(q[8 + 43] == 0x02 && t44_le32(q + 8 + 48) == 20);     /* 0 leaves a time */
        n1 = bcm_escan_build_list(q, sizeof(q), 3, 7, 0, cs, 2);
        assert(bcm_escan_patch(q, n1, 3, 40, 110, 45, BCM_SCANFLAG_LOW_PRIO) == 0);
        assert(t44_le32(q + 8 + 48) == (BCM_SCANTYPE_PASSIVE | 0x02u));
        assert(t44_le32(q + 8 + 56) == 40 && t44_le32(q + 8 + 60) == 110 && t44_le32(q + 8 + 64) == 45);
        assert(bcm_escan_patch(q, 8 + 71, 3, 1, 1, 1, 0) == -1);
        assert(bcm_escan_patch(q, n1, 0, 1, 1, 1, 0) == -1);
    }

    /* 0.1.45.0: event log, oldest first, wraps after BCM_EVLOG_N */
    {
        static bcm_evlog l;
        uint32_t o[BCM_EVLOG_N][2], i;
        memset(&l, 0, sizeof(l));
        assert(bcm_evlog_snapshot(&l, o) == 0);
        bcm_evlog_push(&l, 69, 5);
        bcm_evlog_push(&l, 180, 7);
        assert(bcm_evlog_snapshot(&l, o) == 2 && o[0][0] == 69 && o[1][0] == 180 && o[1][1] == 7);
        for (i = 0; i < BCM_EVLOG_N + 3u; i++)
            bcm_evlog_push(&l, 1000u + i, i);
        assert(bcm_evlog_snapshot(&l, o) == BCM_EVLOG_N);
        assert(o[0][0] == 1003u && o[BCM_EVLOG_N - 1u][0] == 1000u + BCM_EVLOG_N + 2u);
        assert(l.total == BCM_EVLOG_N + 5u);
    }

    {
        /* 0.1.70.4 (P2 hidden SSID): directed SSIDs after the broadcast entry, active only
         * (brcmf_escan_prep: n_ssids in the high half of channel_num, brcmf_ssid_le entries
         * after the rounded channel list) */
        static const uint32_t end[5] = {0, 64, 72, 72, 76}, cn[5] = {0, 60, 68, 68, 72};
        static const uint16_t cs[3] = {0x1001, 0x1006, 0xd024};
        static const uint8_t ss[2][32] = {{'t', 'e', 's', 't', 'a'}, {'x', 'y'}};
        static const uint8_t sl[2] = {5, 2};
        uint8_t lp[1024], bp[1024];
        uint32_t v;
        for (v = 1; v <= 4; v++) {
            size_t ln, bn;
            uint32_t ro = 8u, e0 = 8u + end[v] + ro;
            /* no SSIDs: byte-identical to bcm_escan_build_list */
            bn = bcm_escan_build_list(bp, sizeof(bp), v, 0x8003, 1, cs, 3);
            ln = bcm_escan_build_list_ssids(lp, sizeof(lp), v, 0x8003, 1, cs, 3, ss, sl, 0);
            assert(ln == bn && memcmp(lp, bp, bn) == 0);
            /* two SSIDs: broadcast + 2, count 3 */
            memset(lp, 0xa5, sizeof(lp));
            ln = bcm_escan_build_list_ssids(lp, sizeof(lp), v, 0x8003, 1, cs, 3, ss, sl, 2);
            assert(ln == e0 + 3u * 36u);
            assert(rd32(lp + 8 + cn[v]) == (3u << 16 | 3u));
            assert(rd32(lp + e0) == 0);                                   /* broadcast first */
            assert(rd32(lp + e0 + 36) == 5 && memcmp(lp + e0 + 40, "testa", 5) == 0 && lp[e0 + 45] == 0);
            assert(rd32(lp + e0 + 72) == 2 && memcmp(lp + e0 + 76, "xy", 2) == 0 && lp[e0 + 78] == 0);
            if (v >= 2)
                assert(rd16(lp + 10) == end[v] + ro + 3u * 36u);
            /* EscanReqRaw (BcmBus.c) records bcm_escan_fixed_len bytes: they end before the
             * first SSID entry, and with SSIDs differ from the no-SSID request only in the
             * channel_num count word (and the v2+ length field), so no name reaches the receipt */
            {
                size_t fl = bcm_escan_fixed_len(v), k;
                size_t nn;
                assert(fl && fl <= e0);
                for (k = 0; k + 5u <= fl; k++)
                    assert(memcmp(lp + k, "testa", 5) != 0);
                for (k = 0; k + 2u <= fl; k++)
                    assert(memcmp(lp + k, "xy", 2) != 0);
                bn = bcm_escan_build_list(bp, sizeof(bp), v, 0x8003, 1, cs, 3);
                for (k = 0; k < fl; k++) {
                    int in_cn = k >= 8u + cn[v] && k < 8u + cn[v] + 4u;
                    int in_len = v >= 2 && (k == 10u || k == 11u);
                    if (!in_cn && !in_len)
                        assert(lp[k] == bp[k]);
                }
                for (nn = 0; nn <= 3; nn++) {                     /* any channel count, incl. 0 */
                    size_t l2 = bcm_escan_build_list_ssids(bp, sizeof(bp), v, 0x8003, 1, cs, nn, ss, sl, 2);
                    assert(l2 >= 2u * 36u && fl <= l2 - 3u * 36u);   /* entries = the last 3 x 36 */
                }
            }
            /* passive: SSIDs ignored (a directed probe is an active scan) */
            bn = bcm_escan_build_list(bp, sizeof(bp), v, 0x8003, 0, cs, 3);
            ln = bcm_escan_build_list_ssids(lp, sizeof(lp), v, 0x8003, 0, cs, 3, ss, sl, 2);
            assert(ln == bn && memcmp(lp, bp, bn) == 0);
        }
        {
            static const uint8_t bad[1] = {33};
            assert(bcm_escan_build_list_ssids(lp, sizeof(lp), 2, 1, 1, cs, 3, ss, bad, 1) == 0);  /* > 32 */
            assert(bcm_escan_build_list_ssids(lp, sizeof(lp), 2, 1, 1, cs, 3, ss, sl, 5) == 0);   /* > 4 */
            assert(bcm_escan_build_list_ssids(lp, 8u + 72u + 8u + 2u * 36u, 2, 1, 1, cs, 3, ss, sl, 2) == 0);  /* cap */
            assert(bcm_escan_build_list_ssids(lp, sizeof(lp), 2, 1, 1, cs, 3, NULL, NULL, 1) == 0);
        }
    }

    printf("test_bcm_escan: all tests passed\n");
    return 0;
}
