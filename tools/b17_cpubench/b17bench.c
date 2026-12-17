/* SPDX-License-Identifier: MIT */
/*
 * b17bench: one Windows run that splits the B17 gap (Windows about 11 % below macOS per P thread on
 * 8 MiB SHA256) into clock/steal, memory path and hash code, and records per-thread evidence for
 * B18 (one thread at half rate). PWR11, architect go 2026-11-27. User mode only; nothing installed.
 *
 * Blocks, in order (each: N threads, process affinity mask as cpuload.ps1 sets it, S seconds):
 *   F    dependent add/xor chain -> effective clock seen by the thread (includes time stolen from the vCPU)
 *   C8   BCrypt SHA256, 8 MiB buffer per thread, hashed as 128 x 64 KiB updates + finish
 *   C64  BCrypt SHA256, one 64 KiB buffer (cache resident) hashed 128 x per message + finish
 *   I8   sha256_i (ARMv8 SHA2 intrinsics, same source as the macOS build), 8 MiB, same call pattern
 *   I64  sha256_i, 64 KiB
 *   C8e, I8e  the same on the E affinity (reported separately, not in the B17 rule)
 * Every hash thread first runs F for FPRE seconds (clock drift check per block).
 *
 * Per thread it writes: mask actually obtained (GetThreadGroupAffinity), work, wall seconds, user and
 * kernel seconds (GetThreadTimes), QueryThreadCycleTime, and a histogram of GetCurrentProcessorNumber.
 *
 * Usage: b17bench --selftest
 *        b17bench --run <out.csv> [--seconds 60] [--threads 4] [--affinity 0xF0] [--eaffinity 0x0F]
 *                 [--gap 10] [--fpre 3] [--no-e]
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sha256_i.h"

#ifndef NT_SUCCESS
#define NT_SUCCESS(s) (((NTSTATUS)(s)) >= 0)
#endif

#define MAX_THREADS 16
#define MAX_CPUS 64
#define CHUNK (64u * 1024u)
#define CHUNKS_PER_MSG 128u /* 8 MiB per message for every hash block */
#define BIG (CHUNK * CHUNKS_PER_MSG)
#define F_UNROLL 16u
#define F_ITERS_PER_CHECK (1u << 20)
#define TOOL_VERSION "b17bench 1"

enum kind { K_F, K_C8, K_C64, K_I8, K_I64 };
static const char *kind_name[] = {"F", "C8", "C64", "I8", "I64"};

static volatile LONG g_stop;
static volatile LONG g_ready;
static HANDLE g_go;
static LARGE_INTEGER g_qpf;
static volatile ULONG g_fk1 = 0x9e3779b9u, g_fk2 = 0x7f4a7c15u; /* runtime constants: no folding */
static BCRYPT_ALG_HANDLE g_alg;

struct worker {
    enum kind kind;
    int idx;
    double seconds, fpre;
    /* results */
    unsigned long long work;  /* bytes hashed, or chain iterations */
    unsigned long long fpre_iters;
    double wall, fpre_wall, user_s, kernel_s;
    ULONG64 cycles;
    KAFFINITY mask;
    unsigned long hist[MAX_CPUS];
    int error;
    unsigned char digest[32];
};

static double qpc_s(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)g_qpf.QuadPart;
}

static double ft_s(FILETIME f)
{
    ULARGE_INTEGER u;
    u.LowPart = f.dwLowDateTime;
    u.HighPart = f.dwHighDateTime;
    return (double)u.QuadPart / 1e7;
}

static void note_cpu(struct worker *w)
{
    DWORD n = GetCurrentProcessorNumber();
    if (n < MAX_CPUS)
        w->hist[n]++;
}

/* Two dependent single-cycle ops per step: x = (x + k1) ^ k2. Returns steps done. */
static unsigned long long fchain(struct worker *w, double until, ULONG *sink)
{
    ULONG x = (ULONG)w->idx, k1 = g_fk1, k2 = g_fk2;
    unsigned long long it = 0;
    while (qpc_s() < until && !g_stop) {
        unsigned i;
        for (i = 0; i < F_ITERS_PER_CHECK / F_UNROLL; i++) {
            x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2;
            x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2;
            x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2;
            x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2; x = (x + k1) ^ k2;
        }
        it += F_ITERS_PER_CHECK;
        note_cpu(w);
    }
    *sink ^= x;
    return it;
}

static int hash_msg_bcrypt(const unsigned char *buf, int big, unsigned char out[32], struct worker *w)
{
    BCRYPT_HASH_HANDLE h = NULL;
    unsigned c;
    if (!NT_SUCCESS(BCryptCreateHash(g_alg, &h, NULL, 0, NULL, 0, 0)))
        return -1;
    for (c = 0; c < CHUNKS_PER_MSG; c++) {
        if (!NT_SUCCESS(BCryptHashData(h, (PUCHAR)(buf + (big ? (size_t)c * CHUNK : 0)), CHUNK, 0))) {
            BCryptDestroyHash(h);
            return -1;
        }
    }
    if (!NT_SUCCESS(BCryptFinishHash(h, out, 32, 0))) {
        BCryptDestroyHash(h);
        return -1;
    }
    BCryptDestroyHash(h);
    if (w)
        note_cpu(w);
    return 0;
}

static void hash_msg_i(const unsigned char *buf, int big, unsigned char out[32], struct worker *w)
{
    sha256_i_ctx c;
    unsigned i;
    sha256_i_init(&c);
    for (i = 0; i < CHUNKS_PER_MSG; i++)
        sha256_i_update(&c, buf + (big ? (size_t)i * CHUNK : 0), CHUNK);
    sha256_i_final(&c, out);
    if (w)
        note_cpu(w);
}

static void fill(unsigned char *b, size_t n, unsigned seed)
{
    unsigned x = 1000u + seed;
    size_t i;
    for (i = 0; i < n; i++) {
        x = x * 1103515245u + 12345u;
        b[i] = (unsigned char)(x >> 16);
    }
}

static DWORD WINAPI work(LPVOID arg)
{
    struct worker *w = (struct worker *)arg;
    int big = (w->kind == K_C8 || w->kind == K_I8);
    size_t bytes = big ? BIG : CHUNK;
    unsigned char *buf = NULL;
    ULONG sink = 0;
    GROUP_AFFINITY ga;
    FILETIME c0, e0, k0, u0, k1, u1;
    ULONG64 cy0 = 0, cy1 = 0;
    double t0, until;

    if (w->kind != K_F) {
        buf = (unsigned char *)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!buf) {
            w->error = 1;
        } else {
            fill(buf, bytes, (unsigned)w->idx);
        }
    }
    InterlockedIncrement(&g_ready);
    WaitForSingleObject(g_go, INFINITE);
    if (GetThreadGroupAffinity(GetCurrentThread(), &ga))
        w->mask = ga.Mask;
    if (w->kind != K_F && w->fpre > 0) {
        t0 = qpc_s();
        w->fpre_iters = fchain(w, t0 + w->fpre, &sink);
        w->fpre_wall = qpc_s() - t0;
    }
    GetThreadTimes(GetCurrentThread(), &c0, &e0, &k0, &u0);
    QueryThreadCycleTime(GetCurrentThread(), &cy0);
    t0 = qpc_s();
    until = t0 + w->seconds;
    if (w->kind == K_F) {
        w->work = fchain(w, until, &sink);
    } else if (!w->error) {
        while (qpc_s() < until && !g_stop) {
            if (w->kind == K_C8 || w->kind == K_C64) {
                if (hash_msg_bcrypt(buf, big, w->digest, w)) {
                    w->error = 2;
                    break;
                }
            } else {
                hash_msg_i(buf, big, w->digest, w);
            }
            w->work += BIG;
        }
    }
    w->wall = qpc_s() - t0;
    QueryThreadCycleTime(GetCurrentThread(), &cy1);
    GetThreadTimes(GetCurrentThread(), &c0, &e0, &k1, &u1);
    w->cycles = cy1 - cy0;
    w->user_s = ft_s(u1) - ft_s(u0);
    w->kernel_s = ft_s(k1) - ft_s(k0);
    w->digest[0] ^= (unsigned char)sink;
    if (buf)
        VirtualFree(buf, 0, MEM_RELEASE);
    return 0;
}

static int run_block(FILE *out, const char *tag, enum kind kind, int nthreads, KAFFINITY aff, double seconds,
                     double fpre)
{
    struct worker w[MAX_THREADS];
    HANDLE th[MAX_THREADS];
    int i, err = 0;
    KAFFINITY got_proc = 0, got_sys = 0;
    memset(w, 0, sizeof(w));
    if (!SetProcessAffinityMask(GetCurrentProcess(), aff)) {
        fprintf(stderr, "SetProcessAffinityMask(0x%llx) failed %lu\n", (unsigned long long)aff, GetLastError());
        return -1;
    }
    GetProcessAffinityMask(GetCurrentProcess(), (PDWORD_PTR)&got_proc, (PDWORD_PTR)&got_sys);
    g_stop = 0;
    g_ready = 0;
    ResetEvent(g_go);
    for (i = 0; i < nthreads; i++) {
        w[i].kind = kind;
        w[i].idx = i;
        w[i].seconds = seconds;
        w[i].fpre = fpre;
        th[i] = CreateThread(NULL, 0, work, &w[i], 0, NULL);
        if (!th[i]) {
            fprintf(stderr, "CreateThread failed\n");
            return -1;
        }
    }
    while (g_ready < nthreads)
        Sleep(10);
    SetEvent(g_go);
    WaitForMultipleObjects((DWORD)nthreads, th, TRUE, INFINITE);
    for (i = 0; i < nthreads; i++) {
        double rate, fpre_mhz;
        int c;
        char hist[MAX_CPUS * 16];
        size_t hl = 0;
        CloseHandle(th[i]);
        if (w[i].error)
            err = 1;
        hist[0] = 0;
        for (c = 0; c < MAX_CPUS; c++) {
            if (w[i].hist[c])
                hl += (size_t)snprintf(hist + hl, sizeof(hist) - hl, "%s%d:%lu", hl ? ";" : "", c, w[i].hist[c]);
        }
        if (kind == K_F)
            rate = w[i].wall > 0 ? 2.0 * (double)w[i].work / w[i].wall / 1e6 : 0.0; /* 2 ops per step */
        else
            rate = w[i].wall > 0 ? (double)w[i].work / (1024.0 * 1024.0) / w[i].wall : 0.0;
        fpre_mhz = w[i].fpre_wall > 0 ? 2.0 * (double)w[i].fpre_iters / w[i].fpre_wall / 1e6 : 0.0;
        fprintf(out, "%s,%s,%d,0x%llx,0x%llx,%llu,%.3f,%.3f,%.3f,%llu,%.1f,%.1f,%s,%d\n", tag, kind_name[kind], i,
                (unsigned long long)got_proc, (unsigned long long)w[i].mask, w[i].work, w[i].wall, w[i].user_s,
                w[i].kernel_s, (unsigned long long)w[i].cycles, rate, fpre_mhz, hist, w[i].error);
    }
    fflush(out);
    return err ? -1 : 0;
}

/* ---- self-test ---- */
static int st_fail;

static void tohex(const unsigned char *d, char *o)
{
    int i;
    for (i = 0; i < 32; i++)
        sprintf(o + 2 * i, "%02x", d[i]);
}

static void st_vec(const char *msg, unsigned reps, const char *want)
{
    unsigned char a[32], b[32];
    char ha[65], hb[65];
    sha256_i_ctx c;
    BCRYPT_HASH_HANDLE h = NULL;
    unsigned i;
    size_t n = strlen(msg);
    sha256_i_init(&c);
    BCryptCreateHash(g_alg, &h, NULL, 0, NULL, 0, 0);
    for (i = 0; i < reps; i++) {
        sha256_i_update(&c, msg, n);
        BCryptHashData(h, (PUCHAR)msg, (ULONG)n, 0);
    }
    sha256_i_final(&c, a);
    BCryptFinishHash(h, b, 32, 0);
    BCryptDestroyHash(h);
    tohex(a, ha);
    tohex(b, hb);
    if (strcmp(ha, want) || strcmp(hb, want)) {
        printf("SELFTEST FAIL vector reps=%u i=%s bcrypt=%s\n", reps, ha, hb);
        st_fail++;
    }
}

static int selftest(void)
{
    unsigned char *big = (unsigned char *)VirtualAlloc(NULL, BIG, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    unsigned char a[32], b[32];
    struct worker w;
    ULONG sink = 0;
    double t0, mhz;
    int s;
    st_vec("", 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    st_vec("abc", 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    st_vec("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 1,
           "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    st_vec("a", 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    if (!big)
        return 1;
    for (s = 0; s < 4; s++) {
        fill(big, BIG, (unsigned)s);
        if (hash_msg_bcrypt(big, 1, a, NULL)) {
            printf("SELFTEST FAIL bcrypt\n");
            st_fail++;
        }
        hash_msg_i(big, 1, b, NULL);
        if (memcmp(a, b, 32)) {
            printf("SELFTEST FAIL 8MiB message seed=%d\n", s);
            st_fail++;
        }
        hash_msg_bcrypt(big, 0, a, NULL);
        hash_msg_i(big, 0, b, NULL);
        if (memcmp(a, b, 32)) {
            printf("SELFTEST FAIL 64KiB x128 message seed=%d\n", s);
            st_fail++;
        }
    }
    VirtualFree(big, 0, MEM_RELEASE);
    memset(&w, 0, sizeof(w));
    t0 = qpc_s();
    w.work = fchain(&w, t0 + 0.5, &sink);
    mhz = 2.0 * (double)w.work / (qpc_s() - t0) / 1e6;
    printf("SELFTEST %s backend=%s fchain_mhz=%.0f sink=%lu\n", st_fail ? "FAIL" : "PASS", sha256_i_backend(), mhz,
           sink & 1);
    return st_fail ? 1 : 0;
}

static const char *arg_val(int argc, char **argv, const char *name, const char *def)
{
    int i;
    for (i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], name))
            return argv[i + 1];
    return def;
}

static int has_arg(int argc, char **argv, const char *name)
{
    int i;
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], name))
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    const char *outp;
    FILE *out;
    double seconds, gap, fpre;
    int threads, rc = 0;
    KAFFINITY paff, eaff;
    static const enum kind order[] = {K_F, K_C8, K_C64, K_I8, K_I64};
    size_t b;
    SYSTEMTIME st;

    QueryPerformanceFrequency(&g_qpf);
    if (!NT_SUCCESS(BCryptOpenAlgorithmProvider(&g_alg, BCRYPT_SHA256_ALGORITHM, NULL, 0))) {
        printf("B17 FAIL BCryptOpenAlgorithmProvider\n");
        return 2;
    }
    if (has_arg(argc, argv, "--selftest"))
        return selftest();
    outp = arg_val(argc, argv, "--run", NULL);
    if (!outp) {
        fprintf(stderr, "usage: b17bench --selftest | --run <out.csv> [--seconds 60] [--threads 4] [--affinity 0xF0] "
                        "[--eaffinity 0x0F] [--gap 10] [--fpre 3] [--no-e]\n");
        return 2;
    }
    seconds = atof(arg_val(argc, argv, "--seconds", "60"));
    gap = atof(arg_val(argc, argv, "--gap", "10"));
    fpre = atof(arg_val(argc, argv, "--fpre", "3"));
    threads = atoi(arg_val(argc, argv, "--threads", "4"));
    paff = (KAFFINITY)_strtoui64(arg_val(argc, argv, "--affinity", "0xF0"), NULL, 16);
    eaff = (KAFFINITY)_strtoui64(arg_val(argc, argv, "--eaffinity", "0x0F"), NULL, 16);
    if (threads < 1 || threads > MAX_THREADS || seconds <= 0 || !paff) {
        fprintf(stderr, "bad arguments\n");
        return 2;
    }
    if (selftest())
        return 3; /* never measure with a wrong hash */
    out = fopen(outp, "w");
    if (!out) {
        fprintf(stderr, "cannot open %s\n", outp);
        return 2;
    }
    GetSystemTime(&st);
    fprintf(out, "# %s backend=%s start=%04u-%02u-%02uT%02u:%02u:%02uZ threads=%d affinity=0x%llx eaffinity=0x%llx "
                 "seconds=%.1f fpre=%.1f gap=%.1f\n",
            TOOL_VERSION, sha256_i_backend(), st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, threads,
            (unsigned long long)paff, (unsigned long long)eaff, seconds, fpre, gap);
    fprintf(out, "cluster,block,thread,proc_mask,thread_mask,work,wall_s,user_s,kernel_s,cycles,rate,fpre_mhz,cpu_hist,"
                 "error\n");
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS);
    for (b = 0; b < sizeof(order) / sizeof(order[0]); b++) {
        printf("B17 BLOCK P %s\n", kind_name[order[b]]);
        fflush(stdout);
        if (run_block(out, "P", order[b], threads, paff, seconds, fpre))
            rc = 1;
        Sleep((DWORD)(gap * 1000.0));
    }
    if (!has_arg(argc, argv, "--no-e") && eaff) {
        printf("B17 BLOCK E C8\n");
        fflush(stdout);
        if (run_block(out, "E", K_C8, threads, eaff, seconds, fpre))
            rc = 1;
        Sleep((DWORD)(gap * 1000.0));
        printf("B17 BLOCK E I8\n");
        fflush(stdout);
        if (run_block(out, "E", K_I8, threads, eaff, seconds, fpre))
            rc = 1;
    }
    GetSystemTime(&st);
    fprintf(out, "# end=%04u-%02u-%02uT%02u:%02u:%02uZ rc=%d\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
            st.wSecond, rc);
    fclose(out);
    printf("B17_DONE rc=%d out=%s\n", rc, outp);
    BCryptCloseAlgorithmProvider(g_alg, 0);
    return rc;
}
