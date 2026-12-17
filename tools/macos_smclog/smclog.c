/* SPDX-License-Identifier: MIT */
/*
 * smclog: unprivileged 1 Hz SMC key logger for macOS (PWR11 all-core parity item, architect order 2026-11-27).
 * Reads the same keys the Windows sensor set uses (config/j313-thermal.json: TCMz, Te3z, TB0T) through the
 * AppleSMC IOKit user client, so the macOS onset temperature of the all-core frequency slide can be compared
 * with Windows readings of the same keys. No sudo: the AppleSMC user client serves key reads to any user.
 *
 * Protocol (public, as used by smcFanControl/Stats; Asahi documents the SMC key format): IOServiceOpen("AppleSMC"),
 * IOConnectCallStructMethod selector 2 with an 80-byte SMCKeyData struct; command 9 = read key info
 * (size + FourCC type), command 5 = read bytes. Types decoded: "flt " (IEEE float, little endian on Apple
 * silicon), "ui8 ", "ui16", "ui32", "sp78" (signed 8.8 fixed point, big endian).
 *
 * Usage: smclog <out.csv> <seconds> [KEY ...]      (default keys TCMz Te3z TB0T; 0 seconds = one sample)
 *        smclog --list <prefix>                    (keys starting with prefix, e.g. "T", with type and value)
 * Output: utc,t_s,key,value,raw_hex,type,status  (status 0 = ok; the Windows smc-log.csv column set)
 * Build: clang -O2 -Wall -Wextra -framework IOKit -framework CoreFoundation -o smclog smclog.c
 */
#include <IOKit/IOKitLib.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define KERNEL_INDEX_SMC 2
#define SMC_CMD_READ_BYTES 5
#define SMC_CMD_READ_INDEX 8
#define SMC_CMD_READ_KEYINFO 9

typedef struct {
    uint8_t major, minor, build, reserved;
    uint16_t release;
} smc_vers;
typedef struct {
    uint16_t version, length;
    uint32_t cpu, gpu, mem;
} smc_plimit;
typedef struct {
    uint32_t size, type;
    uint8_t attr;
} smc_keyinfo;
typedef struct {
    uint32_t key;
    smc_vers vers;
    smc_plimit plimit;
    smc_keyinfo info;
    uint8_t result, status, data8;
    uint32_t data32;
    uint8_t bytes[32];
} smc_data;
_Static_assert(sizeof(smc_data) == 80, "SMCKeyData layout");

static io_connect_t conn;

static uint32_t fourcc(const char *s)
{
    return (uint32_t)(uint8_t)s[0] << 24 | (uint32_t)(uint8_t)s[1] << 16 | (uint32_t)(uint8_t)s[2] << 8 | (uint8_t)s[3];
}

static void unfourcc(uint32_t v, char o[5])
{
    o[0] = (char)(v >> 24); o[1] = (char)(v >> 16); o[2] = (char)(v >> 8); o[3] = (char)v; o[4] = 0;
}

static kern_return_t call(smc_data *in, smc_data *out)
{
    size_t n = sizeof(*out);
    return IOConnectCallStructMethod(conn, KERNEL_INDEX_SMC, in, sizeof(*in), out, &n);
}

/* returns 0 ok; fills bytes, size, type */
static int read_key(uint32_t key, uint8_t bytes[32], uint32_t *size, uint32_t *type)
{
    smc_data in, out;
    memset(&in, 0, sizeof(in));
    memset(&out, 0, sizeof(out));
    in.key = key;
    in.data8 = SMC_CMD_READ_KEYINFO;
    if (call(&in, &out) != KERN_SUCCESS || out.result != 0)
        return 1;
    *size = out.info.size;
    *type = out.info.type;
    if (*size == 0 || *size > 32)
        return 2;
    in.info.size = *size;
    in.data8 = SMC_CMD_READ_BYTES;
    memset(&out, 0, sizeof(out));
    if (call(&in, &out) != KERN_SUCCESS || out.result != 0)
        return 3;
    memcpy(bytes, out.bytes, 32);
    return 0;
}

static double decode(const uint8_t *b, uint32_t size, uint32_t type, int *ok)
{
    char t[5];
    unfourcc(type, t);
    *ok = 1;
    if (!strcmp(t, "flt ") && size == 4) {
        float f;
        memcpy(&f, b, 4);
        return f;
    }
    if (!strcmp(t, "ui8 ") && size >= 1)
        return b[0];
    if (!strcmp(t, "ui16") && size >= 2)
        return (double)((uint16_t)b[0] << 8 | b[1]);
    if (!strcmp(t, "ui32") && size >= 4)
        return (double)((uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]);
    if (!strcmp(t, "sp78") && size >= 2)
        return (double)(int16_t)((uint16_t)b[0] << 8 | b[1]) / 256.0;
    *ok = 0;
    return NAN;
}

static double now_mono(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void utc(char *o, size_t n)
{
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    snprintf(o, n, "%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000);
}

static int open_smc(void)
{
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSMC"));
    kern_return_t kr;
    if (!svc) {
        fprintf(stderr, "AppleSMC service not found\n");
        return 1;
    }
    kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "IOServiceOpen(AppleSMC) failed 0x%x (root needed?)\n", kr);
        return 1;
    }
    return 0;
}

static int list(const char *prefix)
{
    uint8_t b[32];
    uint32_t size, type, count = 0, i;
    if (read_key(fourcc("#KEY"), b, &size, &type))
        return 1;
    count = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
    printf("#KEY %u\n", count);
    for (i = 0; i < count; i++) {
        smc_data in, out;
        char k[5], t[5];
        int ok;
        double v;
        memset(&in, 0, sizeof(in));
        memset(&out, 0, sizeof(out));
        in.data8 = SMC_CMD_READ_INDEX;
        in.data32 = i;
        if (call(&in, &out) != KERN_SUCCESS || out.result != 0)
            continue;
        unfourcc(out.key, k);
        if (strncmp(k, prefix, strlen(prefix)))
            continue;
        if (read_key(out.key, b, &size, &type))
            continue;
        unfourcc(type, t);
        v = decode(b, size, type, &ok);
        if (ok)
            printf("%s %s %u %.3f\n", k, t, size, v);
        else
            printf("%s %s %u ?\n", k, t, size);
    }
    return 0;
}

int main(int argc, char **argv)
{
    static const char *defkeys[] = {"TCMz", "Te3z", "TB0T"};
    const char **keys;
    int nkeys, i;
    double secs, t0, next;
    FILE *o;
    if (argc >= 2 && !strcmp(argv[1], "--list")) {
        if (open_smc())
            return 2;
        return list(argc >= 3 ? argv[2] : "T");
    }
    if (argc < 3) {
        fprintf(stderr, "usage: smclog <out.csv> <seconds> [KEY ...] | smclog --list <prefix>\n");
        return 2;
    }
    secs = atof(argv[2]);
    if (argc > 3) {
        keys = (const char **)&argv[3];
        nkeys = argc - 3;
    } else {
        keys = defkeys;
        nkeys = 3;
    }
    for (i = 0; i < nkeys; i++)
        if (strlen(keys[i]) != 4) {
            fprintf(stderr, "key %s is not 4 characters\n", keys[i]);
            return 2;
        }
    if (open_smc())
        return 2;
    o = fopen(argv[1], "w");
    if (!o)
        return 2;
    fprintf(o, "utc,t_s,key,value,raw_hex,type,status\n");
    t0 = next = now_mono();
    do {
        char u[40];
        utc(u, sizeof(u));
        for (i = 0; i < nkeys; i++) {
            uint8_t b[32];
            uint32_t size = 0, type = 0, j;
            char t[5] = "----", hex[65] = "";
            int rc = read_key(fourcc(keys[i]), b, &size, &type), ok = 0;
            double v = NAN;
            if (!rc) {
                unfourcc(type, t);
                for (j = 0; j < size && j < 32; j++)
                    snprintf(hex + 2 * j, 3, "%02x", b[j]);
                v = decode(b, size, type, &ok);
            }
            fprintf(o, "%s,%.3f,%s,%.3f,%s,%s,%d\n", u, now_mono() - t0, keys[i], v, hex, t, rc ? rc : (ok ? 0 : 4));
        }
        fflush(o);
        next += 1.0;
        while (now_mono() < next)
            usleep(20000);
    } while (now_mono() - t0 < secs);
    fclose(o);
    IOServiceClose(conn);
    return 0;
}
