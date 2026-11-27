/* SPDX-License-Identifier: MIT */
/*
 * b17mac: macOS twin of b17bench (PWR11 B17). Same blocks, same call pattern, same sha256_i source:
 *   F    dependent add/xor chain (2 single-cycle ops per step) -> effective clock in guest time
 *   CC8  CommonCrypto SHA256, 8 MiB per thread as 128 x 64 KiB updates + final
 *   CC64 CommonCrypto, one 64 KiB chunk x 128 per message
 *   I8   sha256_i 8 MiB, I64 sha256_i 64 KiB
 * Hash threads run a 3 s F pre-check. macOS has no CPU affinity: threads run at QOS_CLASS_USER_INITIATED
 * (P cores first); the F chain shows where they ran (P ~2988 MHz, E ~2064 MHz on M1).
 * Rates and F use the same guest clock, so rate/F is independent of the guest clock running slow under the HV.
 * No sudo, no network. Build: clang -O2 -Wall -Wextra -o b17mac b17mac.c sha256_i.c
 * Run:   ./b17mac <out.csv> [threads=4] [seconds=60]
 */
#include <CommonCrypto/CommonDigest.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/qos.h>
#include <time.h>
#include <unistd.h>
#include "sha256_i.h"

#define MAXT 16
#define CHUNK (64u * 1024u)
#define NCH 128u
#define BIG (CHUNK * NCH)
#define FCHECK (1u << 20)

enum kind { F, CC8, CC64, I8, I64 };
static const char *kname[] = {"F", "CC8", "CC64", "I8", "I64"};
static volatile uint32_t k1 = 0x9e3779b9u, k2 = 0x7f4a7c15u;

struct w {
    enum kind kind;
    int idx;
    double seconds, fpre;
    unsigned long long work, fsteps;
    double wall, fwall;
    unsigned sink;
};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static unsigned long long fchain(double until, unsigned *sink)
{
    uint32_t x = *sink, a = k1, b = k2;
    unsigned long long n = 0;
    while (now() < until) {
        for (unsigned i = 0; i < FCHECK / 16; i++) {
            x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b;
            x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b;
            x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b;
            x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b; x = (x + a) ^ b;
        }
        n += FCHECK;
    }
    *sink ^= x;
    return n;
}

static void msg(enum kind k, const unsigned char *buf, unsigned char *md)
{
    int big = (k == CC8 || k == I8);
    if (k == CC8 || k == CC64) {
        CC_SHA256_CTX c;
        CC_SHA256_Init(&c);
        for (unsigned i = 0; i < NCH; i++)
            CC_SHA256_Update(&c, buf + (big ? (size_t)i * CHUNK : 0), CHUNK);
        CC_SHA256_Final(md, &c);
    } else {
        sha256_i_ctx c;
        sha256_i_init(&c);
        for (unsigned i = 0; i < NCH; i++)
            sha256_i_update(&c, buf + (big ? (size_t)i * CHUNK : 0), CHUNK);
        sha256_i_final(&c, md);
    }
}

static void *run(void *arg)
{
    struct w *w = arg;
    unsigned char md[32], *buf = NULL;
    size_t n = (w->kind == CC8 || w->kind == I8) ? BIG : CHUNK;
    double t0;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    if (w->kind != F) {
        uint32_t x = 1000u + (uint32_t)w->idx;
        buf = malloc(n);
        if (!buf)
            return NULL;
        for (size_t i = 0; i < n; i++) {
            x = x * 1103515245u + 12345u;
            buf[i] = (unsigned char)(x >> 16);
        }
        t0 = now();
        w->fsteps = fchain(t0 + w->fpre, &w->sink);
        w->fwall = now() - t0;
    }
    t0 = now();
    if (w->kind == F) {
        w->work = fchain(t0 + w->seconds, &w->sink);
    } else {
        while (now() < t0 + w->seconds) {
            msg(w->kind, buf, md);
            w->work += BIG;
        }
        w->sink ^= md[0];
    }
    w->wall = now() - t0;
    free(buf);
    return NULL;
}

static int selftest(void)
{
    unsigned char *b = malloc(BIG), a[32], c[32];
    int fail = 0;
    if (!b)
        return 1;
    for (int s = 0; s < 3; s++) {
        uint32_t x = 7u + (uint32_t)s;
        for (size_t i = 0; i < BIG; i++) {
            x = x * 1103515245u + 12345u;
            b[i] = (unsigned char)(x >> 16);
        }
        msg(CC8, b, a);
        msg(I8, b, c);
        fail |= memcmp(a, c, 32) != 0;
        msg(CC64, b, a);
        msg(I64, b, c);
        fail |= memcmp(a, c, 32) != 0;
    }
    free(b);
    return fail;
}

int main(int argc, char **argv)
{
    int nt = argc > 2 ? atoi(argv[2]) : 4;
    double secs = argc > 3 ? atof(argv[3]) : 60.0;
    FILE *o;
    if (argc < 2 || nt < 1 || nt > MAXT || secs <= 0) {
        fprintf(stderr, "usage: b17mac <out.csv> [threads=4] [seconds=60]\n");
        return 2;
    }
    if (selftest()) {
        printf("B17MAC SELFTEST FAIL backend=%s\n", sha256_i_backend());
        return 3;
    }
    printf("B17MAC SELFTEST PASS backend=%s\n", sha256_i_backend());
    o = fopen(argv[1], "w");
    if (!o)
        return 2;
    fprintf(o, "# b17mac 1 backend=%s threads=%d seconds=%.1f fpre=3.0 gap=10.0\n", sha256_i_backend(), nt, secs);
    fprintf(o, "block,thread,work,wall_s,rate,fpre_mhz\n");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    for (int k = F; k <= I64; k++) {
        struct w ws[MAXT];
        pthread_t th[MAXT];
        memset(ws, 0, sizeof(ws));
        printf("B17MAC BLOCK %s\n", kname[k]);
        fflush(stdout);
        for (int i = 0; i < nt; i++) {
            ws[i].kind = (enum kind)k;
            ws[i].idx = i;
            ws[i].seconds = secs;
            ws[i].fpre = 3.0;
            pthread_create(&th[i], NULL, run, &ws[i]);
        }
        for (int i = 0; i < nt; i++)
            pthread_join(th[i], NULL);
        for (int i = 0; i < nt; i++) {
            double rate = k == F ? 2.0 * (double)ws[i].work / ws[i].wall / 1e6
                                 : (double)ws[i].work / 1048576.0 / ws[i].wall;
            double fp = ws[i].fwall > 0 ? 2.0 * (double)ws[i].fsteps / ws[i].fwall / 1e6 : 0.0;
            fprintf(o, "%s,%d,%llu,%.3f,%.1f,%.1f\n", kname[k], i, ws[i].work, ws[i].wall, rate, fp);
        }
        fflush(o);
        sleep(10);
    }
    fclose(o);
    printf("B17MAC_DONE out=%s\n", argv[1]);
    return 0;
}
