#ifndef AGX_D3D12_PROBE_WICDUMP_H
#define AGX_D3D12_PROBE_WICDUMP_H
/* WICDUMP (architect 2026-11-27, GPU line WIC-OURS-DUMP-PLAN.md): read our own TA / 3D work items from the KMD's
 * receipt-only dump (device value Wom1WorkItemDump, render-admission/include/render_wic_dump.h) and write them as a
 * WIC1 file, the format of the macOS 15.7.8 path-B capture, so tools/agx_wic15.py reads both sides.
 * Named step only; the probe's own device is used for the adapter LUID, no GPU work is submitted. Run it while
 * GravityMark renders:
 *   agx_d3d12_probe_wicdump_arm64.exe only WICDUMP
 * Environment (all optional):
 *   WICDUMP_PID       target process id; default: the first process whose image name starts with "GravityMark"
 *                     (0 = every process)
 *   WICDUMP_DELAY_MS  arm delay after the process is found, default 45000 (past GravityMark's scene load)
 *   WICDUMP_MAX       TA items and 3D items to capture, each, default 144 (36 frames of R1/R3/R5/R7)
 *   WICDUMP_MAX_CL    compute items to capture, default 144 (36 frames of C0/C2/C4/C6); TA + 3D + CL <= 448
 *   WICDUMP_OUT       output file, default wicdump-<pid>.bin in the current directory
 *   WICDUMP_TIMEOUT_S how long to wait for the capture after the delay, default 120
 *   WICDUMP_WAIT_S    how long to wait for the GravityMark process to appear (the step may start before it), default 180
 * Lines: WICDUMP_STATUS ..., WICDUMP_FILE <path> bytes <n> slots <n> kicks <n>, AGX_D3D12_WICDUMP: PASS|FAIL.
 * PASS = the KMD reported DONE (all limits reached), every committed slot was read, no slot drop, file written.
 * The mirror struct below must stay identical to ADMISSION_WIC_QUERY (tests/test_render_wic_dump.py checks it). */
#include <tlhelp32.h>

#define WICQ_MAGIC 0x53545041u /* "APTS", ADMISSION_GPU_TIMESTAMP_QUERY_MAGIC */
#define WICQ_VERSION 1u
#define WICQ_DATA 0x5400u
#define WICQ_STATUS 0u
#define WICQ_ARM 1u
#define WICQ_READ_SLOT 2u
#define WICQ_READ_KICKS 3u
#define WICQ_FREE 4u
#define WICQ_KICK_CAPACITY 8192u
typedef struct _WICQ {
    unsigned int Magic, Version, Bytes, Command;
    unsigned int Pid, ArmDelayMs, MaxTa, Max3d;
    unsigned int Index, Count, Status, Slots;
    unsigned int NextSlot, CapturedTa, Captured3d, Drops;
    unsigned int Skipped, Misses, KickCount, KickDrops;
    unsigned int TaDoorbell, D3Doorbell, ComputeDoorbell, SlotBytes;
    unsigned int TaRing, D3Ring, ClRing, MaxCl;
    unsigned int CapturedCl, Reserved[3];
    unsigned long long QpcFrequency, VaLow, VaHigh, VaLow2, VaHigh2;
    unsigned char Data[WICQ_DATA];
} WICQ;

typedef NTSTATUS (APIENTRY *WICQ_OPEN)(D3DKMT_OPENADAPTERFROMLUID *);
typedef NTSTATUS (APIENTRY *WICQ_ESCAPE)(const D3DKMT_ESCAPE *);
typedef NTSTATUS (APIENTRY *WICQ_CLOSE)(const D3DKMT_CLOSEADAPTER *);

static NTSTATUS wicq_call(WICQ_ESCAPE escape, D3DKMT_HANDLE adapter, WICQ *q, unsigned int command) {
    D3DKMT_ESCAPE request;
    q->Magic = WICQ_MAGIC; q->Version = WICQ_VERSION; q->Bytes = (unsigned int)sizeof(*q); q->Command = command;
    memset(&request, 0, sizeof(request));
    request.hAdapter = adapter;
    request.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    request.pPrivateDriverData = q;
    request.PrivateDriverDataSize = (UINT)sizeof(*q);
    return escape(&request);
}

static unsigned int wicq_env(const char *name, unsigned int dflt) {
    char buf[32];
    DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return n && n < sizeof(buf) ? (unsigned int)strtoul(buf, NULL, 0) : dflt;
}

static unsigned int wicq_find_pid(const char *prefix) {
    PROCESSENTRY32 pe;
    unsigned int pid = 0u;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0u;
    pe.dwSize = sizeof(pe);
    if (Process32First(snap, &pe)) {
        do {
            if (_strnicmp(pe.szExeFile, prefix, strlen(prefix)) == 0) { pid = (unsigned int)pe.th32ProcessID; break; }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

static void wicq_rec(FILE *f, const char *kind, unsigned int ring, unsigned int flags, unsigned int item,
    unsigned long long tus, unsigned long long va, const void *data, unsigned int bytes) {
    unsigned char h[32];
    memcpy(h, kind, 4);
    h[4] = (unsigned char)ring; h[5] = (unsigned char)(ring >> 8); h[6] = (unsigned char)flags; h[7] = (unsigned char)(flags >> 8);
    memcpy(h + 8, &item, 4); memcpy(h + 12, &tus, 8); memcpy(h + 20, &va, 8); memcpy(h + 28, &bytes, 4);
    fwrite(h, 1, sizeof(h), f);
    if (bytes) fwrite(data, 1, bytes, f);
}

static int wicdump(ID3D12Device *device, ID3D12CommandQueue *queue, ID3D12Fence *fence, UINT64 base) {
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    WICQ_OPEN open_adapter = gdi ? (WICQ_OPEN)(void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid") : NULL;
    WICQ_ESCAPE escape = gdi ? (WICQ_ESCAPE)(void *)GetProcAddress(gdi, "D3DKMTEscape") : NULL;
    WICQ_CLOSE close_adapter = gdi ? (WICQ_CLOSE)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter") : NULL;
    D3DKMT_OPENADAPTERFROMLUID open;
    D3DKMT_CLOSEADAPTER close;
    WICQ *q = (WICQ *)calloc(1, sizeof(WICQ));
    unsigned int pid, delay, max, maxcl, timeout, slots_read = 0u, kicks_read = 0u, i, done = 0u, ok = 0u;
    char out[MAX_PATH], json[1024];
    unsigned char *kicks = NULL;
    FILE *f = NULL;
    NTSTATUS st;
    ULONGLONG t0;
    (void)queue; (void)fence; (void)base;
    memset(&open, 0, sizeof(open));
    memset(&close, 0, sizeof(close));
    if (!q || !open_adapter || !escape || !close_adapter) { puts("AGX_D3D12_WICDUMP: FAIL setup"); free(q); return 1; }
    ID3D12Device_GetAdapterLuid(device, &open.AdapterLuid);
    if (open_adapter(&open) < 0) { puts("AGX_D3D12_WICDUMP: FAIL open adapter"); free(q); return 1; }
    pid = wicq_env("WICDUMP_PID", 0xffffffffu);
    if (pid == 0xffffffffu) {
        const unsigned int wait_s = wicq_env("WICDUMP_WAIT_S", 180u);
        const ULONGLONG w0 = GetTickCount64();
        while ((pid = wicq_find_pid("GravityMark")) == 0u && GetTickCount64() - w0 < 1000ull * wait_s) Sleep(500);
    }
    delay = wicq_env("WICDUMP_DELAY_MS", 45000u);
    max = wicq_env("WICDUMP_MAX", 144u);
    maxcl = wicq_env("WICDUMP_MAX_CL", 144u);
    timeout = wicq_env("WICDUMP_TIMEOUT_S", 120u);
    if (!GetEnvironmentVariableA("WICDUMP_OUT", out, sizeof(out))) sprintf_s(out, sizeof(out), "wicdump-%u.bin", pid);
    printf("WICDUMP pid=%u delay_ms=%u max=%u max_cl=%u timeout_s=%u out=%s\n", pid, delay, max, maxcl, timeout, out);
    st = wicq_call(escape, open.hAdapter, q, WICQ_STATUS);
    printf("WICDUMP_STATUS initial st=0x%08lx status=%u\n", (unsigned long)st, q->Status);
    if (st < 0 || q->Status == 3u) { printf("AGX_D3D12_WICDUMP: FAIL %s\n", st < 0 ? "escape" : "switch absent (Wom1WorkItemDump)"); goto Close; }
    if (q->Status != 0u) (void)wicq_call(escape, open.hAdapter, q, WICQ_FREE);
    if (!pid && wicq_env("WICDUMP_PID", 0xffffffffu) != 0u) { puts("AGX_D3D12_WICDUMP: FAIL GravityMark process not found"); goto Close; }
    q->Pid = pid; q->ArmDelayMs = delay; q->MaxTa = max; q->Max3d = max; q->MaxCl = maxcl;
    st = wicq_call(escape, open.hAdapter, q, WICQ_ARM);
    printf("WICDUMP_STATUS arm st=0x%08lx status=%u slots=%u\n", (unsigned long)st, q->Status, q->Slots);
    if (st < 0 || q->Status != 1u) { puts("AGX_D3D12_WICDUMP: FAIL arm"); goto Free; }
    t0 = GetTickCount64();
    while (GetTickCount64() - t0 < (ULONGLONG)delay + 1000ull * timeout) {
        Sleep(250);
        st = wicq_call(escape, open.hAdapter, q, WICQ_STATUS);
        if (st < 0) break;
        if (q->Status == 2u) { done = 1u; break; }
    }
    printf("WICDUMP_STATUS end st=0x%08lx status=%u ta=%u 3d=%u cl=%u next=%u drops=%u skipped=%u misses=%u kicks=%u "
           "kick_drops=%u ta_kick=%u d3_kick=%u cl_kick=%u rings=%u,%u,%u va=0x%llx-0x%llx va2=0x%llx-0x%llx\n",
           (unsigned long)st, q->Status, q->CapturedTa, q->Captured3d, q->CapturedCl, q->NextSlot, q->Drops, q->Skipped,
           q->Misses, q->KickCount, q->KickDrops, q->TaDoorbell, q->D3Doorbell, q->ComputeDoorbell, q->TaRing, q->D3Ring,
           q->ClRing, q->VaLow, q->VaHigh, q->VaLow2, q->VaHigh2);
    {
        const unsigned int next = q->NextSlot < q->Slots ? q->NextSlot : q->Slots;
        const unsigned int nk = q->KickCount < WICQ_KICK_CAPACITY ? q->KickCount : WICQ_KICK_CAPACITY;
        const unsigned int ta = q->TaDoorbell, d3 = q->D3Doorbell, cl = q->ComputeDoorbell, tr = q->TaRing, dr = q->D3Ring,
                           cr = q->ClRing;
        const unsigned long long lo = q->VaLow, hi = q->VaHigh;
        const unsigned long long lo2 = q->VaLow2 <= q->VaHigh2 ? q->VaLow2 : lo, hi2 = q->VaLow2 <= q->VaHigh2 ? q->VaHigh2 : hi;
        const unsigned int drops = q->Drops, misses = q->Misses, kdrops = q->KickDrops;
        int n = sprintf_s(json, sizeof(json),
            "{\"source\":\"ours\",\"chan_layout\":\"v13\",\"msg_layout\":\"v13\",\"rings\":[%u,%u,%u],\"ta_kick\":%u,"
            "\"d3_kick\":%u,\"cl_kick\":%u,\"frame_period\":4,\"va_ranges\":[[\"0x%llx\",\"0x%llx\"],[\"0x%llx\",\"0x%llx\"]],"
            "\"pid\":%u,\"delay_ms\":%u,\"max\":%u,\"max_cl\":%u,\"drops\":%u,\"misses\":%u,\"kick_drops\":%u,\"done\":%u}",
            tr, dr, cr, ta, d3, cl, lo, hi, lo2, hi2, pid, delay, max, maxcl, drops, misses, kdrops, done);
        unsigned int ver = 1u, jl = (unsigned int)(n > 0 ? n : 0), flags = 0u;
        if (fopen_s(&f, out, "wb") != 0 || !f) { puts("AGX_D3D12_WICDUMP: FAIL open output"); goto Free; }
        fwrite("WIC1", 1, 4, f); fwrite(&ver, 4, 1, f); fwrite(&jl, 4, 1, f); fwrite(&flags, 4, 1, f); fwrite(json, 1, jl, f);
        for (i = 0u; i < next; ++i) {
            q->Index = i;
            st = wicq_call(escape, open.hAdapter, q, WICQ_READ_SLOT);
            if (st >= 0 && q->Count) { fwrite(q->Data, 1, q->Count, f); ++slots_read; }
        }
        kicks = (unsigned char *)malloc((size_t)nk * 5u + 5u);
        for (i = 0u; kicks && i < nk;) {
            unsigned int j;
            q->Index = i;
            st = wicq_call(escape, open.hAdapter, q, WICQ_READ_KICKS);
            if (st < 0 || !q->Count) break;
            for (j = 0u; j < q->Count; ++j) {
                unsigned int tus, kick;
                memcpy(&tus, q->Data + 8u * j, 4); memcpy(&kick, q->Data + 8u * j + 4u, 4);
                memcpy(kicks + 5u * (i + j), &tus, 4); kicks[5u * (i + j) + 4u] = (unsigned char)kick;
            }
            i += q->Count;
        }
        kicks_read = i;
        for (i = 0u; kicks && i < kicks_read; i += 256u) {
            const unsigned int m = kicks_read - i < 256u ? kicks_read - i : 256u;
            unsigned int tus;
            memcpy(&tus, kicks + 5u * i, 4);
            wicq_rec(f, "KSEQ", 0u, i + m == kicks_read && kdrops ? 2u : 0u, 0u, tus, 0u, kicks + 5u * i, 5u * m);
        }
        printf("WICDUMP_FILE %s bytes %ld slots %u of %u kicks %u\n", out, ftell(f), slots_read, next, kicks_read);
        fclose(f);
        ok = done && slots_read == next && next == q->Slots && drops == 0u;
    }
Free:
    (void)wicq_call(escape, open.hAdapter, q, WICQ_FREE);
    printf("AGX_D3D12_WICDUMP: %s done=%u slots_read=%u kicks=%u\n", ok ? "PASS" : "FAIL", done, slots_read, kicks_read);
Close:
    close.hAdapter = open.hAdapter;
    (void)close_adapter(&close);
    free(kicks);
    free(q);
    return ok ? 0 : 1;
}
#endif
