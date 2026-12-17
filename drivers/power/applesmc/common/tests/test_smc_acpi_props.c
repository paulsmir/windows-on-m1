/* SPDX-License-Identifier: MIT */
/* Host tests for the _DSD property lookup (PWR11). Buffers are built in the acpiioct.h V1 layout. */
#include <stdio.h>
#include <string.h>
#include "../smc_acpi_props.h"

static int failures;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

struct wbuf {
    smc_u8 b[1024];
    smc_u32 n;
};

static smc_u32 hdr(struct wbuf *w, smc_u16 type, smc_u16 len)
{
    smc_u32 at = w->n;
    w->b[w->n++] = (smc_u8)type;
    w->b[w->n++] = (smc_u8)(type >> 8);
    w->b[w->n++] = (smc_u8)len;
    w->b[w->n++] = (smc_u8)(len >> 8);
    return at;
}

static void put_int(struct wbuf *w, smc_u32 v)
{
    hdr(w, SMC_ACPI_ARG_INTEGER, 4);
    memcpy(w->b + w->n, &v, 4);
    w->n += 4;
}

static void put_str(struct wbuf *w, const char *s)
{
    smc_u16 len = (smc_u16)(strlen(s) + 1);
    hdr(w, SMC_ACPI_ARG_STRING, len);
    memcpy(w->b + w->n, s, len);
    w->n += len;
}

static void put_buf16(struct wbuf *w)
{
    hdr(w, SMC_ACPI_ARG_BUFFER, 16);
    memset(w->b + w->n, 0xd8, 16);
    w->n += 16;
}

static smc_u32 pkg_open(struct wbuf *w) { return hdr(w, SMC_ACPI_ARG_PACKAGE, 0); }

static void pkg_close(struct wbuf *w, smc_u32 at)
{
    smc_u16 len = (smc_u16)(w->n - at - 4);
    w->b[at + 2] = (smc_u8)len;
    w->b[at + 3] = (smc_u8)(len >> 8);
}

static void props(struct wbuf *w)
{
    smc_u32 outer = pkg_open(w), p;
    p = pkg_open(w); put_str(w, "apple,sensor-key"); put_str(w, "TCMz"); pkg_close(w, p);
    p = pkg_open(w); put_str(w, "apple,sensor-type"); put_str(w, "flt "); pkg_close(w, p);
    p = pkg_open(w); put_str(w, "apple,sensor-size"); put_int(w, 4); pkg_close(w, p);
    p = pkg_open(w); put_str(w, "apple,sensor-failsafe-dk"); put_int(w, 3852); pkg_close(w, p);
    pkg_close(w, outer);
}

static void test_flattened(void)
{
    /* Evaluator returns the _DSD package's two elements as two arguments. */
    struct wbuf w = { { 0 }, 0 };
    smc_u32 v = 0;
    char s[8];
    put_buf16(&w);
    props(&w);
    CHECK(smc_acpi_prop_str(w.b, w.n, 2, "apple,sensor-key", s, sizeof(s)) == 0 && !strcmp(s, "TCMz"));
    CHECK(smc_acpi_prop_str(w.b, w.n, 2, "apple,sensor-type", s, sizeof(s)) == 0 && !strcmp(s, "flt "));
    CHECK(smc_acpi_prop_u32(w.b, w.n, 2, "apple,sensor-size", &v) == 0 && v == 4);
    CHECK(smc_acpi_prop_u32(w.b, w.n, 2, "apple,sensor-failsafe-dk", &v) == 0 && v == 3852);
    CHECK(smc_acpi_prop_u32(w.b, w.n, 2, "apple,sensor-key", &v) == -1);        /* wrong type */
    CHECK(smc_acpi_prop_str(w.b, w.n, 2, "apple,sensor-size", s, sizeof(s)) == -1);
    CHECK(smc_acpi_prop_u32(w.b, w.n, 2, "apple,sensor-poll-ms", &v) == -1);    /* absent */
    CHECK(smc_acpi_prop_str(w.b, w.n, 2, "apple,sensor-key", s, 3) == 0 && !strcmp(s, "TC"));
}

static void test_wrapped(void)
{
    /* Evaluator returns the whole _DSD package as one argument. */
    struct wbuf w = { { 0 }, 0 };
    smc_u32 v = 0, top = pkg_open(&w);
    put_buf16(&w);
    props(&w);
    pkg_close(&w, top);
    CHECK(smc_acpi_prop_u32(w.b, w.n, 1, "apple,sensor-size", &v) == 0 && v == 4);
}

static void test_malformed(void)
{
    struct wbuf w = { { 0 }, 0 };
    smc_u32 v = 0, i;
    put_buf16(&w);
    props(&w);
    for (i = 0; i < w.n; i++) /* every truncation either finds nothing or a fully-contained value */
        if (smc_acpi_prop_u32(w.b, i, 2, "apple,sensor-failsafe-dk", &v) == 0)
            CHECK(v == 3852);
    w.b[w.n - 3] = 0xff; /* corrupt a length inside the last property */
    (void)smc_acpi_prop_u32(w.b, w.n, 2, "apple,sensor-failsafe-dk", &v);
    CHECK(smc_acpi_prop_u32(w.b, w.n, 99, "apple,sensor-size", &v) == 0); /* count beyond data: stops */
    {
        smc_u8 tiny[3] = { 3, 0, 0 };
        CHECK(smc_acpi_prop_u32(tiny, 3, 1, "x", &v) == -1);
    }
    {
        /* string without its NUL inside DataLength */
        struct wbuf b = { { 0 }, 0 };
        smc_u32 p = pkg_open(&b);
        put_str(&b, "apple,sensor-key");
        hdr(&b, SMC_ACPI_ARG_STRING, 4);
        memcpy(b.b + b.n, "TCMz", 4);
        b.n += 4;
        pkg_close(&b, p);
        {
            char s[8];
            CHECK(smc_acpi_prop_str(b.b, b.n, 1, "apple,sensor-key", s, sizeof(s)) == -1);
        }
    }
}

int main(void)
{
    test_flattened();
    test_wrapped();
    test_malformed();
    if (failures) {
        fprintf(stderr, "test_smc_acpi_props: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_smc_acpi_props: OK\n");
    return 0;
}
