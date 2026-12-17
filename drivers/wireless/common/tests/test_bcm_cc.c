/* SPDX-License-Identifier: MIT */
/* Host test of bcm_cc.c (0.1.72.0 automatic country, WIFI-AUTO-COUNTRY.md): property modes,
 * Country element parsing, per-BSSID votes, consensus, and the policy (first apply, switch
 * hysteresis, association hold, CLM refusal, connect-IE, reset).  Adversarial cases: a single
 * AP, conflicting APs, flapping, a lying AP, user / OFF / legacy values. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_cc.h"

static size_t wstr(uint16_t *w, const char *s)
{
    size_t n = 0;
    while (s[n]) {
        w[n] = (uint16_t)(unsigned char)s[n];
        n++;
    }
    return n;
}

static void test_mode(void)
{
    uint16_t w[8];
    char iso[2];
    size_t n;
    assert(bcm_cc_mode_parse(NULL, 0, iso) == BCM_CCM_AUTO);              /* absent */
    n = wstr(w, ""); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_AUTO);
    n = wstr(w, "0"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_AUTO);   /* legacy default */
    n = wstr(w, "AUTO"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_AUTO);
    n = wstr(w, "OFF"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_OFF);
    n = wstr(w, "FR"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_USER && iso[0] == 'F' && iso[1] == 'R');
    w[0] = 'F'; w[1] = 'R'; w[2] = 0; w[3] = 0;                                /* trailing NULs */
    assert(bcm_cc_mode_parse(w, 4, iso) == BCM_CCM_USER);
    n = wstr(w, "fr"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_BAD);
    n = wstr(w, "F"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_BAD);
    n = wstr(w, "FRA"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_BAD);
    n = wstr(w, "auto"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_BAD);
    n = wstr(w, "00"); assert(bcm_cc_mode_parse(w, n, iso) == BCM_CCM_BAD);
    n = wstr(w, "FR"); assert(bcm_cc_mode_parse(w, n, NULL) == BCM_CCM_BAD);
}

static void test_ie(void)
{
    char cc[2];
    /* SSID ie, then country FR + env ' ' + one triplet (len 6) */
    static const uint8_t ok[] = {0, 2, 'a', 'b', 7, 6, 'F', 'R', ' ', 1, 13, 20};
    static const uint8_t none[] = {0, 2, 'a', 'b', 1, 1, 0x82};
    static const uint8_t shortie[] = {7, 4, 'F', 'R', ' ', 1};
    static const uint8_t odd[] = {7, 7, 'F', 'R', ' ', 1, 13, 20, 0};
    static const uint8_t lower[] = {7, 6, 'f', 'r', ' ', 1, 13, 20};
    static const uint8_t digit[] = {7, 6, '0', '0', ' ', 1, 13, 20};
    static const uint8_t world[] = {7, 6, 'X', 'X', ' ', 1, 13, 20};
    static const uint8_t trunc[] = {0, 2, 'a', 'b', 7, 6, 'F', 'R'};
    assert(bcm_cc_ie_country(ok, sizeof(ok), cc) == BCM_CCIE_OK && cc[0] == 'F' && cc[1] == 'R');
    assert(bcm_cc_ie_country(none, sizeof(none), cc) == BCM_CCIE_NONE);
    assert(bcm_cc_ie_country(NULL, 0, cc) == BCM_CCIE_NONE);
    assert(bcm_cc_ie_country(shortie, sizeof(shortie), cc) == BCM_CCIE_BAD);
    assert(bcm_cc_ie_country(odd, sizeof(odd), cc) == BCM_CCIE_BAD);
    assert(bcm_cc_ie_country(lower, sizeof(lower), cc) == BCM_CCIE_BAD);
    assert(bcm_cc_ie_country(digit, sizeof(digit), cc) == BCM_CCIE_BAD);
    assert(bcm_cc_ie_country(world, sizeof(world), cc) == BCM_CCIE_WORLD);
    assert(bcm_cc_ie_country(trunc, sizeof(trunc), cc) == BCM_CCIE_NONE);  /* malformed run ends the walk */
}

static void mac(uint8_t m[6], unsigned i)
{
    memset(m, 0, 6);
    m[0] = 0x02;
    m[4] = (uint8_t)(i >> 8);
    m[5] = (uint8_t)i;
}

static void add(bcm_cc_votes *v, unsigned i, const char *cc)
{
    uint8_t m[6];
    mac(m, i);
    (void)bcm_cc_votes_add(v, m, BCM_CCIE_OK, cc);
}

static uint32_t cons(const bcm_cc_votes *v, char out[2])
{
    uint32_t t, o;
    return bcm_cc_consensus(v, out, &t, &o);
}

static void test_votes(void)
{
    bcm_cc_votes v;
    char out[2];
    uint8_t m[6];
    unsigned i;
    uint32_t top = 99, oth = 99;
    bcm_cc_votes_reset(&v);
    assert(bcm_cc_consensus(&v, out, &top, &oth) == BCM_CCC_NONE && top == 0 && oth == 0);
    /* single AP: weak, never enough */
    add(&v, 1, "FR");
    assert(cons(&v, out) == BCM_CCC_WEAK);
    /* the same BSSID again (even with another code) does not count */
    mac(m, 1);
    assert(bcm_cc_votes_add(&v, m, BCM_CCIE_OK, "DE") == 0 && v.dup == 1);
    assert(cons(&v, out) == BCM_CCC_WEAK);
    /* 2:0 agree */
    add(&v, 2, "FR");
    assert(cons(&v, out) == BCM_CCC_AGREE && out[0] == 'F' && out[1] == 'R');
    /* 2:1 conflict (border, or one imported AP among two) */
    add(&v, 3, "DE");
    assert(cons(&v, out) == BCM_CCC_CONFLICT);
    /* 3:1 agree */
    add(&v, 4, "FR");
    assert(bcm_cc_consensus(&v, out, &top, &oth) == BCM_CCC_AGREE && top == 3 && oth == 1 && out[0] == 'F');
    /* 5:2 conflict, 6:2 agree */
    add(&v, 5, "FR"); add(&v, 6, "DE");
    assert(cons(&v, out) == BCM_CCC_CONFLICT);                /* 4:2 */
    add(&v, 7, "FR");
    assert(cons(&v, out) == BCM_CCC_CONFLICT);                /* 5:2 */
    add(&v, 8, "FR");
    assert(cons(&v, out) == BCM_CCC_AGREE);                   /* 6:2 */
    /* three countries: others are summed */
    bcm_cc_votes_reset(&v);
    add(&v, 1, "FR"); add(&v, 2, "FR"); add(&v, 3, "FR"); add(&v, 4, "DE"); add(&v, 5, "CH");
    assert(cons(&v, out) == BCM_CCC_CONFLICT);                /* 3:2 */
    /* tie: conflict */
    bcm_cc_votes_reset(&v);
    add(&v, 1, "FR"); add(&v, 2, "FR"); add(&v, 3, "DE"); add(&v, 4, "DE");
    assert(cons(&v, out) == BCM_CCC_CONFLICT);
    /* no-IE / world / malformed do not vote but are counted */
    bcm_cc_votes_reset(&v);
    mac(m, 1); assert(bcm_cc_votes_add(&v, m, BCM_CCIE_NONE, NULL) == 0);
    mac(m, 2); assert(bcm_cc_votes_add(&v, m, BCM_CCIE_WORLD, "XX") == 0);
    mac(m, 3); assert(bcm_cc_votes_add(&v, m, BCM_CCIE_BAD, NULL) == 0);
    assert(v.none == 1 && v.world == 1 && v.malformed == 1 && v.nbss == 0 && cons(&v, out) == BCM_CCC_NONE);
    /* caps: 64 BSS, 8 codes */
    bcm_cc_votes_reset(&v);
    for (i = 0; i < BCM_CC_VOTE_BSS_MAX + 5; i++)
        add(&v, 100 + i, "FR");
    assert(v.nbss == BCM_CC_VOTE_BSS_MAX && v.full == 5);
    bcm_cc_votes_reset(&v);
    {
        char c[2] = {'A', 'A'};
        for (i = 0; i < BCM_CC_VOTE_CC_MAX + 2; i++) {
            c[1] = (char)('A' + i);
            add(&v, 200 + i, c);
        }
        assert(v.ncc == BCM_CC_VOTE_CC_MAX && v.full == 2);
    }
    assert(bcm_cc_votes_add(NULL, m, BCM_CCIE_OK, "FR") == 0);
}

static void test_policy(void)
{
    bcm_cc_auto a;
    char out[2];
    /* AUTO: nothing applied, conflicts / weak never apply */
    bcm_cc_auto_init(&a, BCM_CCM_AUTO, NULL);
    assert(a.source == BCM_CCS_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_WEAK, "FR", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_CONFLICT, "FR", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_NONE, "FR", 0, out) == BCM_CCA_NONE);
    /* first AGREE applies at once, even while associated is impossible (nothing applied) */
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "FR", 0, out) == BCM_CCA_APPLY && out[0] == 'F' && out[1] == 'R');
    bcm_cc_applied(&a, out, BCM_CCS_D11, 1);
    assert(a.source == BCM_CCS_D11 && a.applied[0] == 'F' && a.applied[1] == 'R');
    /* the same code again: nothing */
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "FR", 0, out) == BCM_CCA_NONE);
    /* travel FR -> DE: three consecutive agreeing scans, not associated */
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_NONE && a.streak == 1);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_NONE && a.streak == 2);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_APPLY && out[0] == 'D' && out[1] == 'E');
    bcm_cc_applied(&a, out, BCM_CCS_D11, 1);
    assert(a.applied[0] == 'D' && a.streak == 0);
    /* flapping: a non-agreeing scan or another code resets the streak */
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 0, out) == BCM_CCA_NONE && a.streak == 1);
    assert(bcm_cc_after_scan(&a, BCM_CCC_CONFLICT, "CH", 0, out) == BCM_CCA_NONE && a.streak == 0);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 0, out) == BCM_CCA_NONE && a.streak == 1);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "AT", 0, out) == BCM_CCA_NONE && a.streak == 1);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 0, out) == BCM_CCA_NONE && a.streak == 1);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_NONE && a.streak == 0);  /* back to applied */
    /* associated: an applied auto code never changes under the link */
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 1, out) == BCM_CCA_NONE && a.streak == 0);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 1, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 1, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "CH", 1, out) == BCM_CCA_NONE && a.applied[0] == 'D');
    /* CLM refusal: never retried in this power cycle, the gate state stays */
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_APPLY);
    bcm_cc_applied(&a, out, BCM_CCS_D11, 0);
    assert(a.nrej == 1 && a.applied[0] == 'D' && a.source == BCM_CCS_D11);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_NONE && a.streak == 0);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "ZZ", 0, out) == BCM_CCA_NONE);
    /* radio up / D0: the automatic code is forgotten, rejections too */
    assert(bcm_cc_auto_reset(&a) == 1 && a.source == BCM_CCS_NONE && a.applied[0] == 0 && a.nrej == 0);
    assert(bcm_cc_auto_reset(&a) == 0);
    /* connect-IE with nothing applied (single AP at home) */
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "FR", out) == BCM_CCA_APPLY && out[0] == 'F');
    bcm_cc_applied(&a, out, BCM_CCS_CONNECT, 1);
    assert(a.source == BCM_CCS_CONNECT);
    /* once applied, connect-IE does nothing (a lying AP cannot move it) */
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "US", out) == BCM_CCA_NONE);
    /* connect-IE without a usable element: nothing (gate stays closed) */
    bcm_cc_auto_reset(&a);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_NONE, NULL, out) == BCM_CCA_NONE);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_WORLD, "XX", out) == BCM_CCA_NONE);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_BAD, NULL, out) == BCM_CCA_NONE);
    /* a rejected code is not tried at connect either */
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "QQ", out) == BCM_CCA_APPLY);
    bcm_cc_applied(&a, out, BCM_CCS_CONNECT, 0);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "QQ", out) == BCM_CCA_NONE);
    /* rejected list is bounded */
    {
        char c[2] = {'R', 'A'};
        unsigned i;
        for (i = 0; i < 8; i++) {
            c[1] = (char)('A' + i);
            bcm_cc_applied(&a, c, BCM_CCS_D11, 0);
        }
        assert(a.nrej == BCM_CC_REJECT_MAX);
    }
    /* USER: never auto, never reset */
    bcm_cc_auto_init(&a, BCM_CCM_USER, "FR");
    assert(a.source == BCM_CCS_USER && a.applied[0] == 'F');
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "DE", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "DE", out) == BCM_CCA_NONE);
    assert(bcm_cc_auto_reset(&a) == 0 && a.applied[0] == 'F');
    /* OFF and BAD: never apply anything */
    bcm_cc_auto_init(&a, BCM_CCM_OFF, NULL);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "FR", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "FR", out) == BCM_CCA_NONE);
    bcm_cc_auto_init(&a, BCM_CCM_BAD, NULL);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "FR", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_at_connect(&a, BCM_CCIE_OK, "FR", out) == BCM_CCA_NONE);
    /* AGREE with an invalid code (defensive): nothing */
    bcm_cc_auto_init(&a, BCM_CCM_AUTO, NULL);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, "f1", 0, out) == BCM_CCA_NONE);
    assert(bcm_cc_after_scan(&a, BCM_CCC_AGREE, NULL, 0, out) == BCM_CCA_NONE);
}

/* end to end: one scan's beacons -> votes -> consensus -> policy */
static void test_scenarios(void)
{
    bcm_cc_votes v;
    bcm_cc_auto a;
    char c[2], out[2];
    uint8_t m[6];
    /* one foreign (imported) AP among three local ones: local wins */
    bcm_cc_votes_reset(&v);
    add(&v, 1, "FR"); add(&v, 2, "FR"); add(&v, 3, "FR"); add(&v, 4, "US");
    bcm_cc_auto_init(&a, BCM_CCM_AUTO, NULL);
    assert(bcm_cc_after_scan(&a, cons(&v, c), c, 0, out) == BCM_CCA_APPLY && out[0] == 'F');
    /* a lying single AP and nothing else: no apply from scans */
    bcm_cc_votes_reset(&v);
    add(&v, 9, "US");
    bcm_cc_auto_init(&a, BCM_CCM_AUTO, NULL);
    assert(bcm_cc_after_scan(&a, cons(&v, c), c, 0, out) == BCM_CCA_NONE);
    /* only APs without a Country element: nothing; the connect path decides (or refuses) */
    bcm_cc_votes_reset(&v);
    mac(m, 1); (void)bcm_cc_votes_add(&v, m, BCM_CCIE_NONE, NULL);
    mac(m, 2); (void)bcm_cc_votes_add(&v, m, BCM_CCIE_NONE, NULL);
    assert(bcm_cc_after_scan(&a, cons(&v, c), c, 0, out) == BCM_CCA_NONE);
}

int main(void)
{
    test_mode();
    test_ie();
    test_votes();
    test_policy();
    test_scenarios();
    printf("test_bcm_cc: all tests passed\n");
    return 0;
}
