/* Host test of h0core.c; run by tests/test_h0_fake_sensor.py. */
#include "h0core.h"

#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

static const uint16_t *wide(const char *s)
{
    static uint16_t pool[4][64];
    static unsigned next;
    uint16_t *w = pool[next++ % 4];
    size_t i = 0;
    for (; s[i] != 0 && i < 63; i++) w[i] = (uint16_t)s[i];
    w[i] = 0;
    return w;
}

static void samples(void)
{
    H0_SAMPLE s, bad;
    unsigned char raw[sizeof(s) + 1];
    uint32_t finger = 99;

    h0_sample_make(&s, 1, 7);
    CHECK(h0_sample_parse(&s, sizeof(s), &finger) && finger == 1);
    memcpy(raw + 1, &s, sizeof(s)); /* unaligned */
    CHECK(h0_sample_parse(raw + 1, sizeof(s), &finger) && finger == 1);
    CHECK(!h0_sample_parse(&s, sizeof(s) - 1, &finger) && finger == 0);
    CHECK(!h0_sample_parse(raw, sizeof(raw), &finger));
    CHECK(!h0_sample_parse(NULL, sizeof(s), &finger));
    bad = s; bad.Magic ^= 1; CHECK(!h0_sample_parse(&bad, sizeof(bad), &finger));
    bad = s; bad.Size = 0; CHECK(!h0_sample_parse(&bad, sizeof(bad), &finger));
    bad = s; bad.Finger = 0; CHECK(!h0_sample_parse(&bad, sizeof(bad), &finger));
    bad = s; bad.Finger = H0_FINGERS + 1; CHECK(!h0_sample_parse(&bad, sizeof(bad), &finger));
}

static void enrolment(void)
{
    H0_ENROLLMENT e;
    H0_TEMPLATE t, bad;
    uint32_t i;

    memset(&e, 0, sizeof(e));
    CHECK(h0_enroll_add(&e, 1) == H0_ENROLL_NONE);
    CHECK(h0_enroll_begin(&e));
    CHECK(!h0_enroll_begin(&e));
    for (i = 1; i < H0_SAMPLES_NEEDED; i++) {
        CHECK(h0_enroll_add(&e, 1) == H0_ENROLL_MORE);
        CHECK(h0_enroll_percent(&e) == i * 100u / H0_SAMPLES_NEEDED);
        CHECK(!h0_enroll_template(&e, &t));
        CHECK(h0_enroll_add(&e, 2) == H0_ENROLL_REJECT);
        CHECK(e.Samples == i);
    }
    CHECK(h0_enroll_add(&e, 1) == H0_ENROLL_DONE);
    CHECK(h0_enroll_percent(&e) == 100u);
    CHECK(h0_enroll_add(&e, 1) == H0_ENROLL_REJECT);
    CHECK(h0_enroll_template(&e, &t));
    CHECK(h0_enroll_state(&e) == H0_ENROLL_DONE); /* a failed commit can be repeated */

    CHECK(h0_template_match(&t, sizeof(t), 1));
    CHECK(!h0_template_match(&t, sizeof(t), 2)); /* the stranger */
    CHECK(!h0_template_match(&t, sizeof(t), 0));
    CHECK(!h0_template_match(&t, sizeof(t) - 1, 1));
    CHECK(!h0_template_match(NULL, sizeof(t), 1));
    bad = t; bad.Samples--; CHECK(!h0_template_match(&bad, sizeof(bad), 1));
    bad = t; bad.Magic = H0_SAMPLE_MAGIC; CHECK(!h0_template_match(&bad, sizeof(bad), 1));

    h0_enroll_end(&e);
    CHECK(h0_enroll_state(&e) == H0_ENROLL_NONE);
    CHECK(h0_enroll_begin(&e));
}

static void buffers(void)
{
    CHECK(h0_range_ok(0, 4, 4));
    CHECK(h0_range_ok(2, 2, 4));
    CHECK(!h0_range_ok(2, 3, 4));
    CHECK(!h0_range_ok(0, 0, 4));
    CHECK(!h0_range_ok(5, 1, 4));
    CHECK(!h0_range_ok((size_t)-1, 2, 4));
    CHECK(!h0_range_ok(2, (size_t)-1, 4));
    CHECK(h0_out_plan(0, 64) == H0_OUT_INVALID);
    CHECK(h0_out_plan(3, 64) == H0_OUT_INVALID);
    CHECK(h0_out_plan(4, 64) == H0_OUT_SIZE);
    CHECK(h0_out_plan(63, 64) == H0_OUT_SIZE);
    CHECK(h0_out_plan(64, 64) == H0_OUT_FULL);
}

static void machines(void)
{
    CHECK(h0_is_known_vm(wide("QEMU"), wide("QEMU Virtual Machine")));
    CHECK(h0_is_known_vm(wide("VMware, Inc."), wide("VMware20,1")));
    CHECK(h0_is_known_vm(wide("Parallels International GmbH."), wide("Parallels ARM Virtual Machine")));
    CHECK(h0_is_known_vm(wide("innotek GmbH"), wide("VirtualBox")));
    CHECK(h0_is_known_vm(wide("Microsoft Corporation"), wide("Virtual Machine")));
    CHECK(!h0_is_known_vm(wide("Microsoft Corporation"), wide("Surface Pro")));
    CHECK(!h0_is_known_vm(wide("Apple Inc."), wide("MacBookAir10,1")));
    CHECK(!h0_is_known_vm(wide("Apple Inc."), wide("QEMU")));
    CHECK(!h0_is_known_vm(wide(""), wide("")));
    CHECK(!h0_is_known_vm(NULL, NULL));
    CHECK(!h0_is_known_vm(wide("Microsoft Corporation"), NULL));
}

int main(void)
{
    samples();
    enrolment();
    buffers();
    machines();
    printf(failures ? "h0core: %d failure(s)\n" : "h0core: ok\n", failures);
    return failures != 0;
}
