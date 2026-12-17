/* SPDX-License-Identifier: MIT */
/*
 * Host self-test of sha256_i on macOS: FIPS vectors, random lengths and split updates against
 * CommonCrypto, both backends (ARMv8 intrinsics and scalar), plus a throughput line per backend.
 * Build: clang -O2 -Wall -Wextra -o t test_sha256_i_mac.c sha256_i.c                           (ARM backend)
 *        clang -O2 -Wall -Wextra -DSHA256_I_FORCE_SCALAR -o t test_sha256_i_mac.c sha256_i.c    (scalar)
 */
#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sha256_i.h"

static int fails;

static void hex(const uint8_t *d, char *o)
{
    for (int i = 0; i < 32; i++)
        sprintf(o + 2 * i, "%02x", d[i]);
}

static void check_vec(const char *msg, size_t reps, const char *want)
{
    sha256_i_ctx c;
    uint8_t d[32];
    char h[65];
    sha256_i_init(&c);
    for (size_t i = 0; i < reps; i++)
        sha256_i_update(&c, msg, strlen(msg));
    sha256_i_final(&c, d);
    hex(d, h);
    if (strcmp(h, want)) {
        printf("FAIL vector '%.16s' x%zu: %s\n", msg, reps, h);
        fails++;
    }
}

int main(void)
{
    check_vec("", 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    check_vec("abc", 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    check_vec("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 1,
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    check_vec("a", 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    /* random lengths and split points vs CommonCrypto */
    uint32_t x = 12345;
    uint8_t *buf = malloc(1 << 20);
    for (size_t i = 0; i < (1u << 20); i++) {
        x = x * 1103515245u + 12345u;
        buf[i] = (uint8_t)(x >> 16);
    }
    for (int t = 0; t < 300; t++) {
        x = x * 1103515245u + 12345u;
        size_t n = (x >> 8) % (1u << 20);
        x = x * 1103515245u + 12345u;
        size_t cut = n ? (x >> 8) % n : 0;
        uint8_t a[32], b[32];
        sha256_i_ctx c;
        sha256_i_init(&c);
        sha256_i_update(&c, buf, cut);
        sha256_i_update(&c, buf + cut, n - cut);
        sha256_i_final(&c, a);
        CC_SHA256(buf, (CC_LONG)n, b);
        if (memcmp(a, b, 32)) {
            printf("FAIL random n=%zu cut=%zu\n", n, cut);
            fails++;
            break;
        }
    }
    /* throughput: 64 KiB chunks, 256 MiB */
    struct timespec t0, t1;
    sha256_i_ctx c;
    uint8_t d[32];
    clock_gettime(CLOCK_MONOTONIC, &t0);
    sha256_i_init(&c);
    for (int i = 0; i < 4096; i++)
        sha256_i_update(&c, buf, 65536);
    sha256_i_final(&c, d);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int i = 0; i < 4096; i++)
        CC_SHA256(buf, 65536, d);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double s2 = (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("SHA256_I_SELFTEST %s backend=%s mbps_i=%.0f mbps_cc=%.0f\n", fails ? "FAIL" : "PASS", sha256_i_backend(),
           256.0 / s, 256.0 / s2);
    free(buf);
    return fails ? 1 : 0;
}
