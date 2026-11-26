/* SPDX-License-Identifier: MIT */
/*
 * smcsensor: read-only SMC sensor census and 1 Hz logger for AppleSmc (PWR10, GPU thermal
 * step 0). Talks to the driver through IOCTL_APPLESMC_KEY only; it cannot ask for a write.
 *
 *   smcsensor census <out.csv> [rate]        every key name; T/P/V/I/B keys read once
 *   smcsensor log <out.csv> <seconds> SPEC... 1 Hz, one CSV row per key per second (0 = until Ctrl+C)
 *   smcsensor read SPEC...                   one read of each key, printed
 *
 * SPEC = KEY[:size[:type]], e.g. Tg05, Tg05:4:flt, TB0T:4:flt. type: flt ioft sp78 ui8 ui16
 * ui32 ui64 si8 si16 si32 si64 flag raw. Default: size 4; type flt for T/P/V/I keys of size 4
 * (the type Asahi's macsmc-hwmon reads on Apple silicon; a hint only when no key info exists),
 * raw otherwise. The driver decodes (integer only) and returns value * 1000.
 *
 * Needs an elevated prompt and the device value SmcKeyAccess=1 (see the driver contract in
 * applesmc_ioctl.h). Rates: the logger is fixed at 1 Hz and at most 16 keys (Asahi reads hwmon
 * keys on demand; sensors daemons sample at ~1 Hz); the census paces itself at <= 25 commands/s,
 * the driver's own cap.
 *
 * Build on the host with -DSMCSENSOR_HOST_TEST to test the pure helpers (no Win32 calls).
 */
#ifdef _WIN32
#define _CRT_SECURE_NO_WARNINGS /* fopen/strtoul on fixed, caller-given paths */
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <wctype.h>
#include <initguid.h>
/* GUID_DEVICE_BATTERY (poclass.h / batclass.h), spelled out to avoid a WDK header here. */
DEFINE_GUID(SENSOR_GUID_DEVICE_BATTERY, 0x72631e54, 0x78a4, 0x11d0, 0xbc, 0xf7, 0x00, 0xaa, 0x00,
            0xb7, 0xb3, 0x2a);
#else
#define CTL_CODE(t, f, m, a) (((t) << 16) | ((a) << 14) | ((f) << 2) | (m))
#define METHOD_BUFFERED 0
#define FILE_READ_ACCESS 1
#endif
#include "../windows/include/applesmc_ioctl.h"

typedef char smcsensor_req_size[sizeof(APPLESMC_KEY_REQUEST) == 24 ? 1 : -1];
typedef char smcsensor_resp_size[sizeof(APPLESMC_KEY_RESPONSE) == 120 ? 1 : -1];

#define SENSOR_MAX_KEYS 16
#define SENSOR_CENSUS_MAX_RATE 25u

struct sensor_spec {
    char name[5];
    unsigned int key;  /* FourCC, first character in the top byte */
    unsigned int size;
    unsigned int type; /* FourCC hint, 0 = raw */
};

static const struct {
    const char *name;
    const char *fourcc;
} sensor_types[] = {
    { "flt", "flt " }, { "ioft", "ioft" }, { "sp78", "sp78" }, { "ui8", "ui8 " },
    { "ui16", "ui16" }, { "ui32", "ui32" }, { "ui64", "ui64" }, { "si8", "si8 " },
    { "si16", "si16" }, { "si32", "si32" }, { "si64", "si64" }, { "flag", "flag" },
};

static unsigned int sensor_fourcc(const char *s)
{
    return ((unsigned int)(unsigned char)s[0] << 24) | ((unsigned int)(unsigned char)s[1] << 16) |
           ((unsigned int)(unsigned char)s[2] << 8) | (unsigned int)(unsigned char)s[3];
}

static void sensor_key_str(unsigned int key, char out[5])
{
    int i;
    for (i = 0; i < 4; i++) {
        unsigned char ch = (unsigned char)(key >> (24 - 8 * i));
        out[i] = (ch >= 0x20 && ch <= 0x7e) ? (char)ch : '?';
    }
    out[4] = 0;
}

/* A type FourCC without its padding ("flt " -> "flt"); "raw" when there is none. */
static void sensor_type_str(unsigned int type_source, unsigned int type, char out[5])
{
    int i;
    if (!type_source) {
        snprintf(out, 5, "raw");
        return;
    }
    sensor_key_str(type, out);
    for (i = 3; i > 0 && out[i] == ' '; i--)
        out[i] = 0;
}

/* The sensor classes the driver lets us read (smc_key_read_allowed). */
static int sensor_readable_class(char c)
{
    return c == 'T' || c == 'P' || c == 'V' || c == 'I' || c == 'B';
}

static unsigned int sensor_default_type(const char *key, unsigned int size)
{
    if (size == 4 && (key[0] == 'T' || key[0] == 'P' || key[0] == 'V' || key[0] == 'I'))
        return sensor_fourcc("flt ");
    return 0;
}

/* KEY[:size[:type]]. Returns 0 on success, -1 on a malformed spec. */
static int sensor_parse_spec(const char *arg, struct sensor_spec *out)
{
    const char *p = arg, *colon;
    unsigned int i;
    memset(out, 0, sizeof(*out));
    for (i = 0; i < 4; i++) {
        if (!p[i] || p[i] == ':' || (unsigned char)p[i] < 0x20 || (unsigned char)p[i] > 0x7e)
            return -1;
        out->name[i] = p[i];
    }
    if (p[4] && p[4] != ':')
        return -1;
    out->key = sensor_fourcc(out->name);
    out->size = 4;
    out->type = 0;
    if (!p[4]) {
        out->type = sensor_default_type(out->name, out->size);
        return 0;
    }
    p += 5;
    {
        char *end;
        unsigned long v = strtoul(p, &end, 10);
        if (end == p || v < 1 || v > 32 || (*end && *end != ':'))
            return -1;
        out->size = (unsigned int)v;
        p = end;
    }
    if (!*p) {
        out->type = sensor_default_type(out->name, out->size);
        return 0;
    }
    p++;
    colon = strchr(p, ':');
    if (colon)
        return -1;
    if (strcmp(p, "raw") == 0)
        return 0;
    for (i = 0; i < sizeof(sensor_types) / sizeof(sensor_types[0]); i++)
        if (strcmp(p, sensor_types[i].name) == 0) {
            out->type = sensor_fourcc(sensor_types[i].fourcc);
            return 0;
        }
    return -1;
}

static const char *sensor_refusal_name(unsigned int r)
{
    static const char *names[] = { "ok", "bad-op", "bad-size", "not-allowed", "no-shared-buffer",
                                   "range", "not-ready", "smc-error", "rate", "disabled" };
    return r < sizeof(names) / sizeof(names[0]) ? names[r] : "unknown";
}

/* value * 1000 -> "98.500" (exact, no floating point); empty when not decoded. */
static void sensor_format_milli(long long milli, int decoded, char *buf, size_t n)
{
    unsigned long long mag;
    if (!decoded) {
        if (n)
            buf[0] = 0;
        return;
    }
    mag = milli < 0 ? (unsigned long long)(-(milli + 1)) + 1u : (unsigned long long)milli;
    snprintf(buf, n, "%s%llu.%03llu", milli < 0 ? "-" : "", mag / 1000u, mag % 1000u);
}

static void sensor_hex(const unsigned char *d, unsigned int size, char *buf, size_t n)
{
    unsigned int i;
    size_t o = 0;
    if (n)
        buf[0] = 0;
    for (i = 0; i < size && o + 3 <= n; i++, o += 2)
        snprintf(buf + o, n - o, "%02x", d[i]);
}

/* "ok", or "<refusal>[:0x<result>]" */
static void sensor_status(const APPLESMC_KEY_RESPONSE *r, char *buf, size_t n)
{
    if (r->Refusal == 7u)
        snprintf(buf, n, "%s:0x%02x", sensor_refusal_name(r->Refusal), r->Result);
    else
        snprintf(buf, n, "%s", sensor_refusal_name(r->Refusal));
}

/* utc,t_s,key,value,raw_hex,type,status */
static void sensor_log_line(const char *utc, double t_s, const struct sensor_spec *s,
                            const APPLESMC_KEY_RESPONSE *r, char *buf, size_t n)
{
    char value[40], hex[80], status[40], type[5];
    sensor_format_milli(r->Milli, r->Decoded != 0, value, sizeof(value));
    sensor_hex(r->Data, r->Refusal == 0 ? r->Size : 0, hex, sizeof(hex));
    sensor_status(r, status, sizeof(status));
    sensor_type_str(r->TypeSource, r->Type, type);
    snprintf(buf, n, "%s,%.3f,%s,%s,%s,%s,%s", utc, t_s, s->name, value, hex, type, status);
}

/* Key-path rate cap of the driver: SMC_KEY_RATE_PER_S tokens per second, burst of the same size
 * (common/smc_keys.h; the contract test keeps the two equal). A READ costs 2 tokens when the
 * session has a shared buffer (key info first), else 1 (smc_keypath_do). */
#define SENSOR_KEY_RATE_PER_S 25u

/* Counts the logger must leave between the end of one read cycle and the start of the next so the
 * driver's bucket holds at least n*cost tokens again: (n*cost + 1) tokens of refill, the extra one
 * covering the tool/driver clock rounding. 0 when one cycle cannot fit in the burst at all. */
static long long sensor_cycle_gap(unsigned int n, unsigned int cost, long long freq)
{
    unsigned long long t = (unsigned long long)n * cost + 1u;
    if (t > SENSOR_KEY_RATE_PER_S || freq <= 0)
        return 0;
    return (long long)((t * (unsigned long long)freq + SENSOR_KEY_RATE_PER_S - 1u) /
                       SENSOR_KEY_RATE_PER_S);
}

/* The tick to run after a read cycle that ended at `end` (EXP2976). `next` is the tick that follows
 * the one just logged; ticks are whole periods of `freq` counts from t0. The next cycle starts at
 * the first tick boundary at or after end + gap, so every cycle (n*cost <= burst) finds n*cost
 * tokens whatever the stalls were: a slow logger never bursts into "rate" refusals, it skips
 * ticks, and the skipped ones are counted. On time (a cycle of a few ms) the 1 Hz grid is kept. */
static unsigned int sensor_next_tick(long long t0, long long end, long long freq, long long gap,
                                     unsigned int next, unsigned int *skipped)
{
    long long need, k;
    if (freq <= 0)
        return next;
    need = end + gap - t0;
    k = need <= 0 ? 0 : (need + freq - 1) / freq;
    if (k <= (long long)next)
        return next;
    *skipped += (unsigned int)(k - (long long)next);
    return (unsigned int)k;
}

/* The one-line cause for a failed open or IOCTL (Win32 codes, spelled out for the host test).
 * Printed on stdout and stderr: a scheduled task often keeps only one of them. */
static void sensor_error_text(const char *what, unsigned long e, char *buf, size_t n)
{
    if (e == 5ul) /* ERROR_ACCESS_DENIED */
        snprintf(buf, n, "smcsensor: ERROR %s: access denied; the key path needs an elevated "
                         "administrator token (a scheduled task: run as SYSTEM or with highest "
                         "privileges)", what);
    else if (e == 50ul) /* ERROR_NOT_SUPPORTED */
        snprintf(buf, n, "smcsensor: ERROR %s: key path off (device value SmcKeyAccess is not 1)",
                 what);
    else
        snprintf(buf, n, "smcsensor: ERROR %s: Win32 error %lu", what, e);
}

#ifdef SMCSENSOR_HOST_TEST
/* ---------------- host tests (no Win32) ---------------- */
static int failures;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

/* Simulated logger against the driver's bucket (us clock): random keys/cost, wake-up delays,
 * stalls inside a cycle and before its end is measured. Returns the number of refused reads. */
static unsigned int sim_rng(unsigned int *x) { *x = *x * 1103515245u + 12345u; return (*x >> 8) & 0xffffu; }
struct sim_bucket { unsigned long long last, frac; unsigned int tokens; };
static int sim_take(struct sim_bucket *b, unsigned long long now, unsigned int cost)
{
    const unsigned long long per = 1000000u / SENSOR_KEY_RATE_PER_S;
    if (now > b->last) {
        unsigned long long el = now - b->last + b->frac, add = el / per;
        b->frac = el % per;
        if (b->tokens + add >= SENSOR_KEY_RATE_PER_S) { b->tokens = SENSOR_KEY_RATE_PER_S; b->frac = 0; }
        else b->tokens += (unsigned int)add;
    }
    b->last = now;
    if (cost > b->tokens) return 0;
    b->tokens -= cost;
    return 1;
}
static unsigned int sim_logger(unsigned int seed, int use_gap)
{
    const long long f = 1000000;
    struct sim_bucket b = { 0, 0, SENSOR_KEY_RATE_PER_S };
    unsigned int x = seed, cost = 1 + (sim_rng(&x) & 1u), n = 1 + sim_rng(&x) % ((SENSOR_KEY_RATE_PER_S - 1) / cost);
    unsigned int tick = 0, sk = 0, refused = 0, c, i;
    long long now = 0, gap = use_gap ? sensor_cycle_gap(n, cost, f) : 0;
    sim_take(&b, 0, 1); /* COUNT at start */
    for (c = 0; c < 60; c++) {
        if (now < tick * f) now = tick * f;
        if (sim_rng(&x) % 8 == 0) now += (long long)(sim_rng(&x) % 2500) * 1000; /* late wake-up */
        for (i = 0; i < n; i++) {
            now += 300 + sim_rng(&x) % 500;
            if (sim_rng(&x) % 40 == 0) now += (long long)(sim_rng(&x) % 3000) * 1000; /* stall */
            refused += !sim_take(&b, (unsigned long long)now, cost);
        }
        if (sim_rng(&x) % 16 == 0) now += (long long)(sim_rng(&x) % 2000) * 1000; /* before end */
        tick = sensor_next_tick(0, now, f, gap, tick + 1, &sk);
    }
    return refused;
}

int main(void)
{
    struct sensor_spec s;
    APPLESMC_KEY_RESPONSE r;
    char buf[256];

    CHECK(sensor_parse_spec("Tg05", &s) == 0 && s.size == 4 && s.type == sensor_fourcc("flt "));
    CHECK(s.key == 0x54673035u && strcmp(s.name, "Tg05") == 0);
    CHECK(sensor_parse_spec("TB0T:4", &s) == 0 && s.type == sensor_fourcc("flt "));
    CHECK(sensor_parse_spec("B0AT:2", &s) == 0 && s.size == 2 && s.type == 0);
    CHECK(sensor_parse_spec("B0AT:2:ui16", &s) == 0 && s.type == sensor_fourcc("ui16"));
    CHECK(sensor_parse_spec("Tp09:2:sp78", &s) == 0 && s.type == sensor_fourcc("sp78"));
    CHECK(sensor_parse_spec("TIOF:8:ioft", &s) == 0 && s.size == 8);
    CHECK(sensor_parse_spec("PSTR:4:raw", &s) == 0 && s.type == 0);
    CHECK(sensor_parse_spec("#KEY", &s) == 0 && s.type == 0);
    CHECK(sensor_parse_spec("Tg0", &s) == -1);
    CHECK(sensor_parse_spec("Tg055", &s) == -1);
    CHECK(sensor_parse_spec("Tg05:0", &s) == -1);
    CHECK(sensor_parse_spec("Tg05:33", &s) == -1);
    CHECK(sensor_parse_spec("Tg05:4:float", &s) == -1);
    CHECK(sensor_parse_spec("Tg05:4:flt:x", &s) == -1);
    CHECK(sensor_parse_spec("Tg05:x", &s) == -1);
    CHECK(sensor_parse_spec("T\tg5", &s) == -1);

    sensor_format_milli(98500, 1, buf, sizeof(buf));
    CHECK(strcmp(buf, "98.500") == 0);
    sensor_format_milli(-3250, 1, buf, sizeof(buf));
    CHECK(strcmp(buf, "-3.250") == 0);
    sensor_format_milli(-5, 1, buf, sizeof(buf));
    CHECK(strcmp(buf, "-0.005") == 0);
    sensor_format_milli(-9223372036854775807LL - 1, 1, buf, sizeof(buf));
    CHECK(strcmp(buf, "-9223372036854775.808") == 0);
    sensor_format_milli(1, 0, buf, sizeof(buf));
    CHECK(buf[0] == 0);

    CHECK(sensor_readable_class('T') && sensor_readable_class('B') && !sensor_readable_class('M'));
    CHECK(strcmp(sensor_refusal_name(8), "rate") == 0 && strcmp(sensor_refusal_name(99), "unknown") == 0);

    memset(&r, 0, sizeof(r));
    r.Size = 4;
    r.Data[0] = 0x00; r.Data[1] = 0x00; r.Data[2] = 0xc5; r.Data[3] = 0x42;
    r.Decoded = 1;
    r.Milli = 98500;
    r.Type = sensor_fourcc("flt ");
    r.TypeSource = 2;
    sensor_parse_spec("Tg05", &s);
    sensor_log_line("2026-11-26T10:00:00.000Z", 1.0, &s, &r, buf, sizeof(buf));
    CHECK(strcmp(buf, "2026-11-26T10:00:00.000Z,1.000,Tg05,98.500,0000c542,flt,ok") == 0);
    memset(&r, 0, sizeof(r));
    r.Refusal = 7;
    r.Result = 0x84;
    sensor_log_line("t", 2.5, &s, &r, buf, sizeof(buf));
    CHECK(strcmp(buf, "t,2.500,Tg05,,,raw,smc-error:0x84") == 0);

    sensor_error_text("read", 5ul, buf, sizeof(buf));
    CHECK(strstr(buf, "ERROR read: access denied") && strstr(buf, "elevated") &&
          strstr(buf, "SYSTEM"));
    sensor_error_text("count", 50ul, buf, sizeof(buf));
    CHECK(strstr(buf, "ERROR count: key path off") && strstr(buf, "SmcKeyAccess"));
    sensor_error_text("open", 2ul, buf, sizeof(buf));
    CHECK(strcmp(buf, "smcsensor: ERROR open: Win32 error 2") == 0);

    {
        /* EXP2976 (freq 1000 counts/s, t0 0); 16 keys at cost 1 -> gap (16+1)/25 s = 680 */
        unsigned int skipped = 0, nt;
        long long g = sensor_cycle_gap(16, 1, 1000);
        CHECK(g == 680);
        CHECK(sensor_cycle_gap(12, 2, 1000) == 1000 && sensor_cycle_gap(13, 2, 1000) == 0);
        CHECK(sensor_cycle_gap(24, 1, 1000) == 1000 && sensor_cycle_gap(25, 1, 1000) == 0);
        /* on time: cycle of tick 6 ended at 6010 -> tick 7, no skip */
        CHECK(sensor_next_tick(0, 6010, 1000, g, 7, &skipped) == 7 && skipped == 0);
        /* (a) bench case: tick 6 ran late and ended at 6900 -> not tick 7 (due 100 ms later) but
         * the first boundary >= 6900 + 680, tick 8 */
        nt = sensor_next_tick(0, 6900, 1000, g, 7, &skipped);
        CHECK(nt == 8 && skipped == 1 && nt * 1000LL >= 6900 + g);
        /* (b) 3.4 s stall inside the cycle after tick 5 (ended 8400): first boundary >= 9080 */
        skipped = 0;
        nt = sensor_next_tick(0, 8400, 1000, g, 6, &skipped);
        CHECK(nt == 10 && skipped == 4);
        /* (c) a token bucket identical to smc_keypath_take over 1000 random stall patterns */
        {
            unsigned int seed, refused_gap = 0, refused_nogap = 0;
            for (seed = 1; seed <= 1000; seed++) {
                refused_gap += sim_logger(seed, 1);
                refused_nogap += sim_logger(seed, 0);
            }
            CHECK(refused_gap == 0);
            CHECK(refused_nogap > 0); /* the simulation does reach the cap without the gap */
        }
    }

    if (failures) {
        fprintf(stderr, "test_smcsensor: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_smcsensor: OK\n");
    return 0;
}

#else
/* ---------------- Windows tool ---------------- */
static HANDLE sensor_open(void)
{
    HDEVINFO set = SetupDiGetClassDevsW(&SENSOR_GUID_DEVICE_BATTERY, NULL, NULL,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA ifd;
    DWORD i;
    HANDLE h = INVALID_HANDLE_VALUE;
    if (set == INVALID_HANDLE_VALUE)
        return h;
    ifd.cbSize = sizeof(ifd);
    for (i = 0; SetupDiEnumDeviceInterfaces(set, NULL, &SENSOR_GUID_DEVICE_BATTERY, i, &ifd); i++) {
        DWORD need = 0;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W det;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, NULL, 0, &need, NULL);
        det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)malloc(need);
        if (!det)
            break;
        det->cbSize = sizeof(*det);
        if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, det, need, NULL, NULL)) {
            wchar_t lower[512];
            size_t k;
            for (k = 0; det->DevicePath[k] && k < 511; k++)
                lower[k] = (wchar_t)towlower(det->DevicePath[k]);
            lower[k] = 0;
            if (wcsstr(lower, L"appl0008"))
                h = CreateFileW(det->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                NULL, OPEN_EXISTING, 0, NULL);
        }
        free(det);
        if (h != INVALID_HANDLE_VALUE)
            break;
    }
    SetupDiDestroyDeviceInfoList(set);
    return h;
}

/* Returns 0 when the IOCTL completed (see r->Refusal), else the Win32 error. */
static DWORD sensor_ioctl(HANDLE h, unsigned int op, unsigned int index, unsigned int key,
                          unsigned int size, unsigned int type, APPLESMC_KEY_RESPONSE *r)
{
    APPLESMC_KEY_REQUEST q;
    DWORD got = 0;
    memset(&q, 0, sizeof(q));
    q.Version = APPLESMC_KEY_VERSION;
    q.Op = op;
    q.Index = index;
    q.Key = key;
    q.Size = size;
    q.TypeHint = type;
    memset(r, 0, sizeof(*r));
    if (!DeviceIoControl(h, IOCTL_APPLESMC_KEY, &q, sizeof(q), r, sizeof(*r), &got, NULL))
        return GetLastError();
    return got == sizeof(*r) ? 0 : ERROR_INVALID_DATA;
}

/* One request, waiting out the driver's rate cap (never more than 2 s). */
static DWORD sensor_ioctl_paced(HANDLE h, unsigned int op, unsigned int index, unsigned int key,
                                unsigned int size, unsigned int type, APPLESMC_KEY_RESPONSE *r)
{
    int tries;
    DWORD e = 0;
    for (tries = 0; tries < 20; tries++) {
        e = sensor_ioctl(h, op, index, key, size, type, r);
        if (e || r->Refusal != 8u)
            return e;
        Sleep(100);
    }
    return e;
}

static void sensor_utc(char *buf, size_t n)
{
    SYSTEMTIME st;
    GetSystemTime(&st);
    snprintf(buf, n, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

static int sensor_fail(const char *what, DWORD e)
{
    char line[256];
    sensor_error_text(what, (unsigned long)e, line, sizeof(line));
    printf("%s\n", line);
    fflush(stdout);
    fprintf(stderr, "%s\n", line);
    return 2;
}

static int sensor_census(HANDLE h, const char *path, unsigned int rate)
{
    APPLESMC_KEY_RESPONSE r;
    FILE *f;
    unsigned int count, i;
    DWORD e, gap = 1000u / rate;
    e = sensor_ioctl(h, APPLESMC_KOP_COUNT, 0, 0, 0, 0, &r);
    if (e)
        return sensor_fail("count", e);
    if (r.Refusal)
        return fprintf(stderr, "count: %s\n", sensor_refusal_name(r.Refusal)), 2;
    count = r.Count;
    f = fopen(path, "w");
    if (!f)
        return fprintf(stderr, "cannot write %s\n", path), 2;
    fprintf(f, "index,key,size,raw_hex,type,value,status,shared_buffer\n");
    /* One name per key at `rate`, plus 1..3 reads per sensor key: plan the timeout above this. */
    printf("census: %u keys, %u commands/s, at least %u s\n", count, rate, count / rate + 1u);
    for (i = 0; i < count; i++) {
        char name[5], hex[80], value[40], status[40], type[5];
        unsigned int key, size, found = 0;
        static const unsigned int sizes[] = { 4, 2, 1 };
        unsigned int k;
        e = sensor_ioctl_paced(h, APPLESMC_KOP_BY_INDEX, i, 0, 0, 0, &r);
        Sleep(gap);
        if (e) {
            fclose(f);
            return sensor_fail("by-index", e);
        }
        if (r.Refusal) {
            sensor_status(&r, status, sizeof(status));
            fprintf(f, "%u,,,,,,%s,\n", i, status);
            if (r.Refusal == 9u)
                break; /* disabled after a timeout: stop */
            continue;
        }
        key = r.Key;
        sensor_key_str(key, name);
        if (!sensor_readable_class(name[0])) {
            fprintf(f, "%u,%s,,,,,name-only,\n", i, name);
            continue;
        }
        for (k = 0; k < 3 && !found; k++) {
            size = sizes[k];
            e = sensor_ioctl_paced(h, APPLESMC_KOP_READ, 0, key, size,
                                   sensor_default_type(name, size), &r);
            Sleep(gap);
            if (e) {
                fclose(f);
                return sensor_fail("read", e);
            }
            if (r.Refusal == 0)
                found = 1;
            else if (r.Refusal != 7u)
                break;
        }
        sensor_status(&r, status, sizeof(status));
        sensor_hex(r.Data, found ? r.Size : 0, hex, sizeof(hex));
        sensor_format_milli(r.Milli, r.Decoded != 0, value, sizeof(value));
        sensor_type_str(r.TypeSource, r.Type, type);
        fprintf(f, "%u,%s,%s%u,%s,%s,%s,%s,%u\n", i, name, found ? "" : "?", found ? r.Size : 0u,
                hex, type, value, status, r.SharedBuffer);
        if (r.Refusal == 9u)
            break;
        if ((i & 63u) == 63u) {
            fflush(f);
            printf("  %u/%u\n", i + 1, count);
        }
    }
    printf("census done: requests %u, SMC commands %u, refused %u, errors %u, timeouts %u\n",
           r.Requests, r.Commands, r.Refused, r.Errors, r.Timeouts);
    fclose(f);
    return r.Disabled ? 3 : 0;
}

static volatile LONG sensor_stop;
static BOOL WINAPI sensor_ctrl(DWORD t)
{
    (void)t;
    InterlockedExchange(&sensor_stop, 1);
    return TRUE;
}

static int sensor_log(HANDLE h, const char *path, unsigned int seconds, struct sensor_spec *s,
                      unsigned int n)
{
    LARGE_INTEGER freq, t0, now;
    FILE *f;
    unsigned int tick, i, disabled_ticks = 0, skipped_ticks = 0;
    long long gap;
    APPLESMC_KEY_RESPONSE r;
    DWORD e0;
    memset(&r, 0, sizeof(r));
    /* Access check before the CSV is touched (the count is cached: at most one #KEY read). */
    e0 = sensor_ioctl(h, APPLESMC_KOP_COUNT, 0, 0, 0, 0, &r);
    if (e0)
        return sensor_fail("count", e0);
    QueryPerformanceFrequency(&freq);
    gap = sensor_cycle_gap(n, r.SharedBuffer ? 2u : 1u, freq.QuadPart);
    if (!gap)
        return fprintf(stderr, "smcsensor: %u keys at %u token(s) each do not fit the key-path "
                               "burst of %u per second\n", n, r.SharedBuffer ? 2u : 1u,
                       SENSOR_KEY_RATE_PER_S), 1;
    f = fopen(path, "a");
    if (!f)
        return fprintf(stderr, "cannot write %s\n", path), 2;
    if (ftell(f) == 0)
        fprintf(f, "utc,t_s,key,value,raw_hex,type,status\n");
    SetConsoleCtrlHandler(sensor_ctrl, TRUE);
    QueryPerformanceCounter(&t0);
    for (tick = 0; !sensor_stop && (seconds == 0 || tick < seconds);) {
        LONGLONG due = t0.QuadPart + (LONGLONG)tick * freq.QuadPart; /* 1 Hz, no drift */
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart >= due || sensor_stop)
                break;
            Sleep((DWORD)((due - now.QuadPart) * 1000 / freq.QuadPart) + 1);
        }
        for (i = 0; i < n && !sensor_stop; i++) {
            char utc[40], line[256];
            DWORD e = sensor_ioctl(h, APPLESMC_KOP_READ, 0, s[i].key, s[i].size, s[i].type, &r);
            if (e) {
                fclose(f);
                return sensor_fail("read", e);
            }
            QueryPerformanceCounter(&now);
            sensor_utc(utc, sizeof(utc));
            sensor_log_line(utc, (double)(now.QuadPart - t0.QuadPart) / (double)freq.QuadPart,
                            &s[i], &r, line, sizeof(line));
            fprintf(f, "%s\n", line);
            if (r.Refusal == 9u) {
                /* held off after a timeout: the driver retries after its hold-off, so keep the
                 * 1 Hz cadence and log the "disabled" rows instead of ending the log (EXP2967) */
                if (!disabled_ticks++)
                    fprintf(stderr, "key path held off after a timeout; logging continues\n");
                break;
            }
        }
        fflush(f);
        QueryPerformanceCounter(&now);
        {
            unsigned int before = skipped_ticks;
            tick = sensor_next_tick(t0.QuadPart, now.QuadPart, freq.QuadPart, gap, tick + 1,
                                    &skipped_ticks);
            if (before == 0 && skipped_ticks)
                fprintf(stderr, "logger fell behind; missed ticks are skipped, not replayed\n");
        }
    }
    fclose(f);
    printf("log done: requests %u, SMC commands %u, refused %u, errors %u, timeouts %u, "
           "held-off ticks %u, skipped ticks %u\n",
           r.Requests, r.Commands, r.Refused, r.Errors, r.Timeouts, disabled_ticks, skipped_ticks);
    return disabled_ticks ? 3 : 0;
}

static int sensor_specs(int argc, char **argv, int first, struct sensor_spec *s, unsigned int *n)
{
    int i;
    *n = 0;
    for (i = first; i < argc; i++) {
        if (*n >= SENSOR_MAX_KEYS)
            return fprintf(stderr, "at most %u keys\n", SENSOR_MAX_KEYS), -1;
        if (sensor_parse_spec(argv[i], &s[*n]) != 0)
            return fprintf(stderr, "bad key spec: %s\n", argv[i]), -1;
        (*n)++;
    }
    return *n ? 0 : (fprintf(stderr, "no key given\n"), -1);
}

int main(int argc, char **argv)
{
    struct sensor_spec s[SENSOR_MAX_KEYS];
    unsigned int n;
    HANDLE h;
    int rc;
    if (argc < 2) {
        fprintf(stderr, "usage: smcsensor census <out.csv> [rate<=25] | log <out.csv> <seconds> "
                        "SPEC... | read SPEC...\n");
        return 1;
    }
    if (strcmp(argv[1], "census") == 0 && argc >= 3) {
        unsigned int rate = argc >= 4 ? (unsigned int)strtoul(argv[3], NULL, 10) : 20u;
        if (rate < 1 || rate > SENSOR_CENSUS_MAX_RATE)
            return fprintf(stderr, "rate must be 1..%u\n", SENSOR_CENSUS_MAX_RATE), 1;
        if ((h = sensor_open()) == INVALID_HANDLE_VALUE)
            return sensor_fail("open APPL0008 battery interface", GetLastError());
        rc = sensor_census(h, argv[2], rate);
    } else if (strcmp(argv[1], "log") == 0 && argc >= 5) {
        if (sensor_specs(argc, argv, 4, s, &n))
            return 1;
        if ((h = sensor_open()) == INVALID_HANDLE_VALUE)
            return sensor_fail("open APPL0008 battery interface", GetLastError());
        rc = sensor_log(h, argv[2], (unsigned int)strtoul(argv[3], NULL, 10), s, n);
    } else if (strcmp(argv[1], "read") == 0 && argc >= 3) {
        unsigned int i;
        if (sensor_specs(argc, argv, 2, s, &n))
            return 1;
        if ((h = sensor_open()) == INVALID_HANDLE_VALUE)
            return sensor_fail("open APPL0008 battery interface", GetLastError());
        rc = 0;
        for (i = 0; i < n; i++) {
            APPLESMC_KEY_RESPONSE r;
            char utc[40], line[256];
            DWORD e = sensor_ioctl_paced(h, APPLESMC_KOP_READ, 0, s[i].key, s[i].size, s[i].type, &r);
            if (e) {
                rc = sensor_fail("read", e);
                break;
            }
            sensor_utc(utc, sizeof(utc));
            sensor_log_line(utc, 0.0, &s[i], &r, line, sizeof(line));
            printf("%s shared_buffer=%u\n", line, r.SharedBuffer);
        }
    } else {
        fprintf(stderr, "bad arguments\n");
        return 1;
    }
    CloseHandle(h);
    return rc;
}
#endif
