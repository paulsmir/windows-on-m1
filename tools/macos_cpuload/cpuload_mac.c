/* SPDX-License-Identifier: MIT */
/*
 * cpuload_mac: macOS twin of the Windows bench load cpuload.ps1 (PWR11 thermal policy, EXP2981).
 *
 * N threads each hash their own 8 MiB buffer (deterministic content per thread) with SHA256 in a
 * loop; the main thread prints one CSV row per 10 s window with the MB hashed by each thread in
 * that window, exactly like cpuload.ps1 (`utc,window_s,t0..tN-1,total_mb_s`).
 *
 * Windows hashes with .NET SHA256 (BCrypt, ARMv8 SHA instructions); here CommonCrypto CC_SHA256,
 * which uses the same instructions on Apple silicon. macOS has no user CPU affinity: threads run
 * at QOS_CLASS_USER_INITIATED (P cores first); powermetrics shows where they actually ran.
 *
 * Build: clang -O2 -Wall -Wextra -o cpuload_mac cpuload_mac.c
 * Run:   ./cpuload_mac <threads> <seconds> > out.csv
 * B17 (same hash code as the Windows b17bench): build with the shared portable SHA-256 and pass "i":
 *        clang -O2 -Wall -Wextra -DWITH_SHA256_I -I../b17_cpubench -o cpuload_mac cpuload_mac.c ../b17_cpubench/sha256_i.c
 *        ./cpuload_mac <threads> <seconds> i > out.csv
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
#ifdef WITH_SHA256_I
#include "sha256_i.h"
#endif

#define MAX_THREADS 64
#define BUF_BYTES (8u * 1024u * 1024u)
#define WINDOW_S 10.0

static atomic_ullong bytes_done[MAX_THREADS];
static atomic_int stop_flag;
static int use_i; /* 1: shared sha256_i instead of CC_SHA256 */

struct worker {
    int idx;
};

static void *work(void *arg)
{
    struct worker *w = arg;
    unsigned char md[CC_SHA256_DIGEST_LENGTH];
    unsigned char *buf = malloc(BUF_BYTES);
    uint32_t x = 1000u + (uint32_t)w->idx; /* deterministic content per thread, like cpuload.ps1 */
    size_t i;
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    if (!buf)
        return NULL;
    for (i = 0; i < BUF_BYTES; i++) {
        x = x * 1103515245u + 12345u;
        buf[i] = (unsigned char)(x >> 16);
    }
    while (!atomic_load_explicit(&stop_flag, memory_order_relaxed)) {
#ifdef WITH_SHA256_I
        if (use_i) {
            sha256_i_ctx c;
            size_t off;
            sha256_i_init(&c);
            for (off = 0; off < BUF_BYTES; off += 65536) /* 128 x 64 KiB updates, as b17bench */
                sha256_i_update(&c, buf + off, 65536);
            sha256_i_final(&c, md);
        } else
#endif
            CC_SHA256(buf, BUF_BYTES, md);
        atomic_fetch_add_explicit(&bytes_done[w->idx], BUF_BYTES, memory_order_relaxed);
    }
    free(buf);
    return NULL;
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void utc_stamp(char *out, size_t n)
{
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    snprintf(out, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ", tm.tm_year + 1900, tm.tm_mon + 1,
             tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
}

int main(int argc, char **argv)
{
    pthread_t th[MAX_THREADS];
    struct worker w[MAX_THREADS];
    unsigned long long prev[MAX_THREADS] = {0};
    int n, seconds, i, rows = 0;
    double t0, last, total = 0.0;
    if (argc < 3 || argc > 4 || (n = atoi(argv[1])) < 1 || n > MAX_THREADS || (seconds = atoi(argv[2])) < 1) {
        fprintf(stderr, "usage: cpuload_mac <threads 1..%d> <seconds> [i]\n", MAX_THREADS);
        return 1;
    }
    if (argc == 4) {
#ifdef WITH_SHA256_I
        use_i = (strcmp(argv[3], "i") == 0);
#endif
        if (!use_i) {
            fprintf(stderr, "option \"%s\" needs a build with -DWITH_SHA256_I\n", argv[3]);
            return 1;
        }
    }
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
    printf("utc,window_s");
    for (i = 0; i < n; i++)
        printf(",t%d", i);
    printf(",total_mb_s\n");
    fflush(stdout);
    for (i = 0; i < n; i++) {
        w[i].idx = i;
        if (pthread_create(&th[i], NULL, work, &w[i]) != 0) {
            fprintf(stderr, "pthread_create failed\n");
            return 2;
        }
    }
    t0 = last = now_s();
    while (last - t0 < seconds) {
        double t, win, sum = 0.0;
        char utc[40];
        usleep(200000);
        t = now_s();
        if (t - last < WINDOW_S && t - t0 < seconds)
            continue;
        win = t - last;
        last = t;
        utc_stamp(utc, sizeof(utc));
        printf("%s,%.2f", utc, win);
        for (i = 0; i < n; i++) {
            unsigned long long c = atomic_load(&bytes_done[i]);
            double mb = (double)(c - prev[i]) / (1024.0 * 1024.0);
            prev[i] = c;
            printf(",%.1f", mb);
            sum += mb;
        }
        printf(",%.1f\n", sum / win);
        fflush(stdout);
        total += sum;
        rows++;
    }
    atomic_store(&stop_flag, 1);
    for (i = 0; i < n; i++)
        pthread_join(th[i], NULL);
    fprintf(stderr, "CPULOAD_DONE threads=%d seconds=%d rows=%d mean_total_mb_s=%.1f bufmib=8 impl=%s\n",
            n, seconds, rows, total / (last - t0), use_i ? "sha256_i" : "CC_SHA256");
    return 0;
}
