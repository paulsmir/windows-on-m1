/* SPDX-License-Identifier: MIT */
/* Host test of bcm_sae.c (U-FW bench probe): the IOCTL request checks, the brcmf_wsec_pmk_le
 * layout (mirror of fwil_types.h), the outcome tracker over the firmware event orders brcmfmac
 * handles (brcmf_is_linkup: PSK_SUP and SET_SSID in either order), and the verdicts. */
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_sae.h"
#include "../bcm_join.h"

struct m_pmk { uint16_t key_len; uint16_t flags; uint8_t key[256]; uint16_t opt_len; };

static bcm_sae_req good(void)
{
    bcm_sae_req r;
    memset(&r, 0, sizeof(r));
    r.magic = BCM_SAE_MAGIC_REQ;
    r.version = BCM_SAE_VERSION;
    r.ssid_len = 4;
    memcpy(r.ssid, "test", 4);
    r.pass_len = 8;
    memcpy(r.pass, "abcdefgh", 8);
    r.auth = 3;
    r.hold_s = 10;
    return r;
}

static void test_layout(void)
{
    assert(sizeof(struct m_pmk) == BCM_WSEC_PMK_LEN);
    assert(offsetof(struct m_pmk, key) == 4 && offsetof(struct m_pmk, opt_len) == 260);
    assert(sizeof(bcm_sae_req) == 24 + 32 + 64);
    assert(sizeof(bcm_sae_res) % 4 == 0);
    assert(BCM_SAE_STA_AUTHO == BCM_STA_AUTHO);
    assert(BCM_E_PSK_SUP == 46u && BCM_E_SET_SSID == 0u);
}

static void test_req_check(void)
{
    bcm_sae_req r = good();
    assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_OK);
    assert(bcm_sae_req_check(&r, sizeof(r) - 1) == BCM_SAE_REJ_SIZE);
    assert(bcm_sae_req_check(&r, sizeof(r) + 1) == BCM_SAE_REJ_SIZE);
    assert(bcm_sae_req_check(NULL, sizeof(r)) == BCM_SAE_REJ_SIZE);
    r.magic ^= 1; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_MAGIC); r = good();
    r.version = 2; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_MAGIC); r = good();
    r.ssid_len = 0; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_SSID); r = good();
    r.ssid_len = 33; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_SSID); r = good();
    r.ssid_len = 32; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_OK); r = good();
    r.pass_len = 7; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_PASS_LEN); r = good();
    r.pass_len = 64; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_PASS_LEN); r = good();
    r.pass_len = 63; memset(r.pass, 'x', 63); assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_OK); r = good();
    r.pass[3] = 0x1f; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_PASS_CHAR); r = good();
    r.pass[3] = 0x7f; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_PASS_CHAR); r = good();
    r.pass[3] = 0xc3; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_PASS_CHAR); r = good();
    r.pass[8] = 'z'; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_PASS_CHAR); r = good(); /* tail must be zero */
    r.ssid[4] = 'z'; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_SSID); r = good();
    r.auth = 1; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_AUTH); r = good();
    r.auth = 0; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_OK); r = good();
    r.hold_s = 31; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_REJ_HOLD); r = good();
    r.hold_s = 0; assert(bcm_sae_req_check(&r, sizeof(r)) == BCM_SAE_OK);
}

static void test_pmk(void)
{
    uint8_t out[BCM_WSEC_PMK_LEN + 8];
    struct m_pmk m;
    memset(out, 0xaa, sizeof(out));
    assert(bcm_wsec_pmk_build(out, sizeof(out), (const uint8_t *)"abcdefgh", 8, BCM_WSEC_PASSPHRASE) == BCM_WSEC_PMK_LEN);
    memcpy(&m, out, sizeof(m));
    assert(m.key_len == 8 && m.flags == 1 && memcmp(m.key, "abcdefgh", 8) == 0 && m.opt_len == 0);
    for (size_t i = 8; i < 256; i++)
        assert(m.key[i] == 0);
    assert(out[BCM_WSEC_PMK_LEN] == 0xaa);                       /* nothing beyond the struct */
    /* clear request: brcmf_set_pmk(ifp, NULL, 0) */
    memset(out, 0xaa, sizeof(out));
    assert(bcm_wsec_pmk_build(out, sizeof(out), NULL, 0, 0) == BCM_WSEC_PMK_LEN);
    for (size_t i = 0; i < BCM_WSEC_PMK_LEN; i++)
        assert(out[i] == 0);
    assert(bcm_wsec_pmk_build(out, BCM_WSEC_PMK_LEN - 1, (const uint8_t *)"abcdefgh", 8, 1) == 0);
    assert(bcm_wsec_pmk_build(out, sizeof(out), NULL, 8, 1) == 0);
    {
        uint8_t big[257];
        memset(big, 'a', sizeof(big));
        assert(bcm_wsec_pmk_build(out, sizeof(out), big, 257, 1) == 0);
        assert(bcm_wsec_pmk_build(out, sizeof(out), big, 256, 1) == BCM_WSEC_PMK_LEN);
    }
}

static void test_track(void)
{
    bcm_sae_track t;
    /* SET_SSID then PSK_SUP 6 */
    bcm_sae_track_init(&t);
    assert(t.assoc_status == BCM_SAE_NONE && t.sup_status == BCM_SAE_NONE && t.drop_event == BCM_SAE_NONE);
    assert(bcm_sae_track_event(&t, BCM_E_LINK, 0, 50) == 0);
    assert(bcm_sae_track_event(&t, BCM_E_SET_SSID, 0, 60) == 0);
    assert(bcm_sae_track_event(&t, BCM_E_PSK_SUP, 6, 90) == 1);
    assert(t.assoc_ms == 60 && t.sup_ms == 90 && t.events == 3);
    assert(bcm_sae_verdict(&t, 0, 1, BCM_SAE_STA_AUTHO | 0x10) == BCM_SAE_V_PASS);
    assert(bcm_sae_verdict(&t, 0, 1, 0x10) == BCM_SAE_V_FW_DONE);
    assert(bcm_sae_verdict(&t, 0, 0, 0) == BCM_SAE_V_FW_DONE);
    /* PSK_SUP first (brcmf_is_linkup accepts either order) */
    bcm_sae_track_init(&t);
    assert(bcm_sae_track_event(&t, BCM_E_PSK_SUP, 6, 40) == 0);
    assert(bcm_sae_track_event(&t, BCM_E_SET_SSID, 0, 45) == 1);
    /* intermediate PSK_SUP states do not end the wait; a failure state does */
    bcm_sae_track_init(&t);
    assert(bcm_sae_track_event(&t, BCM_E_SET_SSID, 0, 10) == 0);
    assert(bcm_sae_track_event(&t, BCM_E_PSK_SUP, 4, 20) == 0);   /* WAIT_M1 */
    assert(bcm_sae_track_event(&t, BCM_E_PSK_SUP, 7, 30) == 1);   /* TIMEOUT */
    assert(t.sup_status == 7 && bcm_sae_verdict(&t, 0, 0, 0) == BCM_SAE_V_SUP_FAIL);
    /* association failure */
    bcm_sae_track_init(&t);
    assert(bcm_sae_track_event(&t, BCM_E_SET_SSID, 1, 900) == 1);
    assert(bcm_sae_verdict(&t, 0, 0, 0) == BCM_SAE_V_ASSOC_FAIL);
    /* deauth before completion */
    bcm_sae_track_init(&t);
    assert(bcm_sae_track_event(&t, BCM_E_DEAUTH_IND, 0, 300) == 1);
    assert(t.drop_event == ((uint32_t)BCM_E_DEAUTH_IND << 16) && bcm_sae_verdict(&t, 0, 0, 0) == BCM_SAE_V_DROPPED);
    /* link-down (LINK with flags clear is not visible here: LINK alone never ends the wait) */
    bcm_sae_track_init(&t);
    assert(bcm_sae_track_event(&t, BCM_E_DISASSOC_IND, 3, 300) == 1);
    /* a drop after completion is recorded, the outcome stays */
    bcm_sae_track_init(&t);
    (void)bcm_sae_track_event(&t, BCM_E_SET_SSID, 0, 1);
    (void)bcm_sae_track_event(&t, BCM_E_PSK_SUP, 6, 2);
    (void)bcm_sae_track_event(&t, BCM_E_DEAUTH, 0, 3);
    assert(t.drop_event == ((uint32_t)BCM_E_DEAUTH << 16) && bcm_sae_verdict(&t, 0, 1, BCM_SAE_STA_AUTHO) == BCM_SAE_V_PASS);
    /* nothing: timeout; a refused step wins */
    bcm_sae_track_init(&t);
    assert(bcm_sae_verdict(&t, 0, 0, 0) == BCM_SAE_V_TIMEOUT);
    assert(bcm_sae_verdict(&t, BCM_SAE_STEP_PMK, 0, 0) == BCM_SAE_V_REFUSED);
    /* counts saturate at the tracker, never wrap into a false outcome */
    bcm_sae_track_init(&t);
    for (int i = 0; i < 1000; i++)
        assert(bcm_sae_track_event(&t, BCM_E_LINK, 0, (uint32_t)i) == 0);
    assert(t.events == 1000);
}

int main(void)
{
    test_layout();
    test_req_check();
    test_pmk();
    test_track();
    puts("test_bcm_sae: OK");
    return 0;
}
