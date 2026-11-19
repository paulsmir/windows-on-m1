/* Host tests of bcm_receipt.c (D16 receipts on demand). */
#include "../bcm_receipt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static void w(uint16_t *out, const char *s)
{
    size_t i;
    for (i = 0; s[i]; i++)
        out[i] = (uint16_t)(unsigned char)s[i];
    out[i] = 0;
}

static int same_name(const uint16_t *a, const char *s)
{
    size_t i;
    for (i = 0; s[i]; i++)
        if (a[i] != (uint16_t)(unsigned char)s[i])
            return 0;
    return a[i] == 0;
}

static uint32_t get_dword(const bcm_rc *c, const char *name, int *found)
{
    uint32_t i, len, v = 0;
    uint16_t type;
    const uint16_t *n;
    const uint8_t *d;
    *found = 0;
    for (i = 0; i < bcm_rc_count(c); i++)
        if (bcm_rc_at(c, i, &n, &type, &d, &len) == BCM_RC_OK && same_name(n, name)) {
            *found = 1;
            memcpy(&v, d, sizeof(v));
        }
    return v;
}

static void test_put_update_iterate(void)
{
    static bcm_rc c;
    static uint8_t arena[BCM_RC_ARENA];
    uint16_t a[32], b[32];
    uint32_t v, i;
    int found;
    uint8_t blob[64], big[300];
    const uint16_t *n;
    uint16_t type;
    const uint8_t *d;
    uint32_t len;
    bcm_rc_init(&c, arena, sizeof(arena));
    w(a, "LiveTxPosted");
    w(b, "LiveTxStatus");
    v = 5;
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    v = 6;
    CHECK(bcm_rc_put(&c, b, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    v = 7;
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);   /* update in place */
    CHECK(bcm_rc_count(&c) == 2);
    CHECK(get_dword(&c, "LiveTxPosted", &found) == 7 && found);
    CHECK(get_dword(&c, "LiveTxStatus", &found) == 6 && found);
    CHECK(bcm_rc_dirty(&c) == 3);
    bcm_rc_clean(&c);
    CHECK(bcm_rc_dirty(&c) == 0);
    /* binary, then a longer value under the same name (moves), then shorter (in place) */
    for (i = 0; i < sizeof(blob); i++)
        blob[i] = (uint8_t)i;
    for (i = 0; i < sizeof(big); i++)
        big[i] = (uint8_t)(255u - (i & 0xffu));
    w(a, "ScanRing");
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_BINARY, blob, sizeof(blob)) == BCM_RC_OK);
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_BINARY, big, sizeof(big)) == BCM_RC_OK);
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_BINARY, blob, 8) == BCM_RC_OK);
    CHECK(bcm_rc_count(&c) == 3);
    CHECK(bcm_rc_at(&c, 2, &n, &type, &d, &len) == BCM_RC_OK && same_name(n, "ScanRing") &&
          type == BCM_RC_T_BINARY && len == 8 && memcmp(d, blob, 8) == 0);
    /* empty binary value */
    w(a, "Empty");
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_BINARY, NULL, 0) == BCM_RC_OK);
    CHECK(bcm_rc_at(&c, 3, &n, &type, &d, &len) == BCM_RC_OK && len == 0);
    CHECK(bcm_rc_at(&c, 4, &n, &type, &d, &len) == BCM_RC_FULL);
}

static void test_names(void)
{
    static bcm_rc c;
    static uint8_t arena[4096];
    uint16_t name[200];
    uint32_t v = 1, i;
    bcm_rc_init(&c, arena, sizeof(arena));
    name[0] = 0;
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_BADNAME);
    for (i = 0; i < 150; i++)
        name[i] = 'A';
    name[150] = 0;
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_BADNAME);
    name[BCM_RC_NAME_MAX] = 0;
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    /* names differing only in the last unit are different entries */
    w(name, "Abc1");
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    w(name, "Abc2");
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    CHECK(bcm_rc_count(&c) == 3);
    /* no arena: never cached */
    bcm_rc_init(&c, NULL, 0);
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_FULL);
}

static void test_full_detaches(void)
{
    static bcm_rc c;
    static uint8_t arena[256];
    uint16_t a[16], b[16];
    uint8_t blob[200];
    uint32_t v = 9, len;
    const uint16_t *n;
    uint16_t type;
    const uint8_t *d;
    memset(blob, 0x5a, sizeof(blob));
    bcm_rc_init(&c, arena, sizeof(arena));
    w(a, "A");
    w(b, "B");
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    /* a growth that does not fit detaches the entry: a publish must not write the stale 9 */
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_BINARY, blob, sizeof(blob)) == BCM_RC_OK);
    CHECK(bcm_rc_put(&c, a, BCM_RC_T_BINARY, arena, 250) == BCM_RC_FULL);
    CHECK(bcm_rc_at(&c, 0, &n, &type, &d, &len) == BCM_RC_DETACHED);
    /* a new name that does not fit is refused and leaves no partial entry */
    CHECK(bcm_rc_put(&c, b, BCM_RC_T_BINARY, blob, sizeof(blob)) == BCM_RC_FULL);
    CHECK(bcm_rc_count(&c) == 1);
}

static void test_many_entries(void)
{
    static bcm_rc c;
    static uint8_t arena[BCM_RC_ARENA];
    uint16_t name[16];
    uint32_t i, v;
    int found, over = 0;
    char s[16];
    bcm_rc_init(&c, arena, sizeof(arena));
    for (i = 0; i < BCM_RC_ENTRIES + 10u; i++) {
        snprintf(s, sizeof(s), "R%u", i);
        w(name, s);
        v = i;
        if (bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) != BCM_RC_OK)
            over++;
    }
    CHECK(bcm_rc_count(&c) == BCM_RC_ENTRIES);
    CHECK(over == 10);
    CHECK(get_dword(&c, "R0", &found) == 0 && found);
    CHECK(get_dword(&c, "R1023", &found) == 1023 && found);
    CHECK(get_dword(&c, "R1024", &found) == 0 && !found);
    /* updates of existing names still succeed when the table is full */
    w(name, "R5");
    v = 55;
    CHECK(bcm_rc_put(&c, name, BCM_RC_T_DWORD, &v, 4) == BCM_RC_OK);
    CHECK(get_dword(&c, "R5", &found) == 55 && found);
}

static void test_always_list(void)
{
    uint16_t n[64];
    static const char *const yes[] = {"DropLinkNow", "ScanSelfNow", "FaultInjectIoctlTimeout", "ReceiptNow",
                                      "ReceiptGen", "FwTrap", "FwTrapAction", "FwTrapRecordGone",
                                      "DeviceGone", "DeviceGoneWhere", "PrevFwTrapAddr", "StallSnap2",
                                      "WlanD0ExitTarget", "StopResetUsed", "FlrStatus", "MbFwHalt"};
    static const char *const no[] = {"LiveTxPosted", "WlanConnectTasks", "StallEpisodes", "ScanRing",
                                     "DropLinkRuns", "ScanSelfNowX", "ReceiptNo", "FwTra", "Stop",
                                     "PrevStopReaders", "TxStatusHist", "AssocChanClass", ""};
    size_t i;
    int prefix;
    for (i = 0; i < sizeof(yes) / sizeof(yes[0]); i++) {
        w(n, yes[i]);
        if (!bcm_receipt_always(n))
            printf("  always? %s\n", yes[i]);
        CHECK(bcm_receipt_always(n));
    }
    for (i = 0; i < sizeof(no) / sizeof(no[0]); i++) {
        w(n, no[i]);
        if (bcm_receipt_always(n))
            printf("  not always? %s\n", no[i]);
        CHECK(!bcm_receipt_always(n));
    }
    CHECK(!bcm_receipt_always(NULL));
    CHECK(bcm_receipt_always_count() > 10);
    CHECK(bcm_receipt_always_at(bcm_receipt_always_count(), NULL) == NULL);
    CHECK(strcmp(bcm_receipt_always_at(0, &prefix), "DropLinkNow") == 0 && !prefix);
}

int main(void)
{
    test_put_update_iterate();
    test_names();
    test_full_detaches();
    test_many_entries();
    test_always_list();
    if (failures) {
        printf("%d failure(s)\n", failures);
        return 1;
    }
    printf("test_bcm_receipt OK\n");
    return 0;
}
