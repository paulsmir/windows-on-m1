/* Host exercise of the K48 output gate (drivers/apple-agx/mesa/winsys/agx_d3d12_k48_gate.h, included verbatim) with a
 * mocked owner: buffers are host memory, copies are memcpy, a dispatch runs a host model of k48's three store sites
 * (counter add at cb[12]+55 on u4, a slot word at cb[6]+n on u3, nine vec4 at vec4 cb[4]+9n on u1, n < cb[0]); the
 * shadow pipeline appends the same items in reverse order (atomics reorder, the verdict sorts).
 * EXP3007 lesson: the gate was never run before hardware and refused at its first region on GM's 128-256 MiB root views.
 * usage: k48_gate_host <dir> <big|small|gm3015> [noreadback|noread|lowmem]   prints RECEIPT <name> <hr> <words...>,
 * AFTER_GATE / AFTER_POLL live <readback buffers>, writes <dir>/k48gate.bin */
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

typedef unsigned int UINT;
typedef unsigned long DWORD;
typedef int BOOL;
typedef long HRESULT;
typedef long LONG;
typedef FILE *HANDLE;
#define TRUE 1
#define FALSE 0
#define S_OK ((HRESULT)0)
#define E_FAIL ((HRESULT)0x80004005L)
#define E_OUTOFMEMORY ((HRESULT)0x8007000EL)
#define SUCCEEDED(h) ((HRESULT)(h) >= 0)
#define FAILED(h) ((HRESULT)(h) < 0)
#define MAX_PATH 260
#define _TRUNCATE ((size_t)-1)
#define HEAP_ZERO_MEMORY 8u
#define GENERIC_WRITE 0x40000000u
#define CREATE_ALWAYS 2u
#define FILE_ATTRIBUTE_NORMAL 0x80u
#define INVALID_HANDLE_VALUE ((HANDLE)0)
static void *GetProcessHeap() { return nullptr; }
static void *HeapAlloc(void *, unsigned flags, size_t n) { return flags & HEAP_ZERO_MEMORY ? calloc(1, n) : malloc(n); }
static BOOL HeapFree(void *, unsigned, void *p) { free(p); return TRUE; }
static int strncpy_s(char *d, size_t n, const char *s, size_t) { snprintf(d, n, "%s", s); return 0; }
static int _snprintf_s(char *d, size_t n, size_t, const char *f, ...) {
  va_list a; va_start(a, f); int r = vsnprintf(d, n, f, a); va_end(a); return r;
}
static HANDLE CreateFileA(const char *path, unsigned, unsigned, void *, unsigned, unsigned, void *) {
  std::string p(path); for (auto &c : p) if (c == '\\') c = '/';
  return fopen(p.c_str(), "wb");
}
static BOOL WriteFile(HANDLE f, const void *p, DWORD n, DWORD *w, void *) { *w = (DWORD)fwrite(p, 1, n, f); return *w == n; }
static BOOL CloseHandle(HANDLE f) { fclose(f); return TRUE; }
typedef union { struct { DWORD LowPart; LONG HighPart; } u; long long QuadPart; } LARGE_INTEGER;
typedef struct { DWORD dwLength, dwMemoryLoad; unsigned long long ullTotalPhys, ullAvailPhys, ullTotalPageFile,
                 ullAvailPageFile, ullTotalVirtual, ullAvailVirtual, ullAvailExtendedVirtual; } MEMORYSTATUSEX;
static unsigned long long g_avail_mb = 1053; /* EXP3020: available MB at the gate dispatch inside GM */
static BOOL GlobalMemoryStatusEx(MEMORYSTATUSEX *m) { m->ullAvailPhys = g_avail_mb << 20; return TRUE; }
static long long g_qpc = 0;
static BOOL QueryPerformanceCounter(LARGE_INTEGER *t) { t->QuadPart = (g_qpc += 24000); return TRUE; } /* 1 ms */
static BOOL QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 24000000; return TRUE; }

/* the owner types the gate uses (field names as in agx_d3d12_windows.h) */
typedef struct { void *Resource; unsigned long long GpuVa; void *Cpu; unsigned long long Bytes; } AGX_D3D12_BUFFER;
#define AGX_D3D12_UAV_SLOTS 8
typedef struct {
  const AGX_D3D12_BUFFER *Buffer; unsigned long long Offset, Bytes; int Format; int Texture;
  unsigned Level, FirstLayer, Layers; const AGX_D3D12_BUFFER *Counter; unsigned long long CounterOffset;
} AGX_D3D12_UAV;
#define AGX_D3D12_CBV_SLOTS 14
typedef struct { const AGX_D3D12_BUFFER *Buffer; unsigned long long Offset; const void *Data; unsigned Bytes; } AGX_D3D12_CBV;
#define AGX_D3D12_SRV_SLOTS 128
typedef struct { const AGX_D3D12_BUFFER *Buffer; unsigned long long Offset, Bytes; } AGX_D3D12_SRV;
#define AGX_D3D12_SAMPLER_SLOTS 16
typedef struct { unsigned Filter; } AGX_D3D12_SAMPLER;
typedef struct { const AGX_D3D12_BUFFER *Buffer; unsigned long long Offset; } AGX_D3D12_INDIRECT;
typedef struct { int Id; } AGX_D3D12_COMPUTE; /* 1 ours, 2 shadow */
struct AgxK48Gate;
typedef struct AGX_D3D12_OWNER { struct AgxK48Gate *K48Gate; void *Context; } AGX_D3D12_OWNER;
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER *) {} };
struct pipe_resource;

static void AdmissionUmdDiagnostic(const char *name, HRESULT hr, const UINT *v, UINT n) {
  printf("RECEIPT %s 0x%08x", name, (unsigned)hr);
  for (UINT i = 0; i < n; ++i) printf(" %08x", v[i]);
  printf("\n");
}
static bool g_fail_readback = false;
/* EXP3015 model: the gate's copies stay busy until a synchronised read waits for their batch (or, without one, until a
 * later dispatch submits it) */
static bool g_busy = false, g_fail_read = false;
static int g_live = 0;
static void AgxD3d12OwnerSetReadbackIntent(AGX_D3D12_OWNER *, BOOL) {}
static HRESULT AgxD3d12OwnerCreateBuffer(AGX_D3D12_OWNER *, unsigned long long bytes, BOOL, AGX_D3D12_BUFFER *out) {
  if (g_fail_readback) return E_OUTOFMEMORY;
  out->Cpu = calloc(1, bytes); out->Resource = out->Cpu; out->Bytes = bytes; out->GpuVa = 0;
  if (out->Cpu) ++g_live;
  return out->Cpu ? S_OK : E_OUTOFMEMORY;
}
static void AgxD3d12OwnerDestroyBuffer(AGX_D3D12_OWNER *, AGX_D3D12_BUFFER *b) {
  if (b->Cpu) --g_live;
  free(b->Cpu); memset(b, 0, sizeof(*b));
}
static HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *b, unsigned long long off, unsigned n,
                                       void *d) {
  if (g_fail_read) return E_FAIL;
  g_busy = false;
  memcpy(d, static_cast<const char *>(b->Cpu) + off, n);
  return S_OK;
}
static BOOL AgxD3d12OwnerCpuMapIsPrivate(AGX_D3D12_OWNER *, const void *) { return FALSE; }
static BOOL AgxWin32AsahiResourceBusy(void *, struct pipe_resource *) { return g_busy; }
static HRESULT AgxD3d12OwnerCopy(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *dst, unsigned long long doff,
                                 const AGX_D3D12_BUFFER *src, unsigned long long soff, unsigned long long n) {
  if (doff + n > dst->Bytes || soff + n > src->Bytes) return E_FAIL;
  memmove(static_cast<char *>(dst->Cpu) + doff, static_cast<const char *>(src->Cpu) + soff, n);
  g_busy = true;
  return S_OK;
}
static const UINT kItems = 5;
static HRESULT AgxD3d12OwnerDispatch(AGX_D3D12_OWNER *, const AGX_D3D12_COMPUTE *c, const AGX_D3D12_UAV *u,
                                     const AGX_D3D12_CBV *cb, const AGX_D3D12_SRV *, const AGX_D3D12_SAMPLER *, unsigned,
                                     unsigned, unsigned, const AGX_D3D12_INDIRECT *) {
  const UINT *p = static_cast<const UINT *>(cb[1].Data);
  auto at = [&](int slot, unsigned long long byte) {
    return reinterpret_cast<UINT *>(static_cast<char *>(u[slot].Buffer->Cpu) + u[slot].Offset + byte);
  };
  UINT *ctr = at(4, 4ull * (p[12] + 55u));
  for (UINT k = 0; k < kItems; ++k) {
    const UINT item = c->Id == 2 ? kItems - 1u - k : k; /* the shadow appends in reverse order */
    const UINT n = (*ctr)++;
    if (n >= p[0]) { *at(4, 4ull * p[12]) |= 8192u; continue; }
    *at(3, 4ull * (p[6] + n)) = 1000u + item;
    UINT *r = at(1, 16ull * (p[4] + 9ull * n));
    for (UINT w = 0; w < 36; ++w) r[w] = item * 0x01010101u + w;
  }
  return S_OK;
}
#include "agx_d3d12_k48_gate.h"

int main(int argc, char **argv) {
  if (argc < 3) return 2;
  /* gm3015: EXP3015's real params - cb[6] = cb[12] = 0 (slots and counter each at the start of their own UAV view),
   * so the counter word 55 lies inside the slots range; 52 items before, so the appended slot words cover word 55. */
  const bool gm3015 = !strcmp(argv[2], "gm3015");
  const bool big = gm3015 || !strcmp(argv[2], "big");
  g_fail_readback = argc > 3 && !strcmp(argv[3], "noreadback");
  g_fail_read = argc > 3 && !strcmp(argv[3], "noread");
  if (argc > 3 && !strcmp(argv[3], "lowmem")) g_avail_mb = 300; /* under 256 MB + the three sets (69 MB) */
  AGX_D3D12_OWNER owner = {};
  /* GM-like bindings: five root UAV views spanning the rest of their buffers; params b1 as root constants */
  const unsigned long long sizes_big[5] = {128ull << 20, 210ull << 20, 64ull << 20, 32ull << 20, 256ull << 20};
  const unsigned long long sizes_small[5] = {1u << 20, 1u << 20, 1u << 20, 1u << 20, 1u << 20};
  AGX_D3D12_BUFFER buf[5] = {};
  AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS] = {};
  for (int i = 0; i < 5; ++i) {
    buf[i].Bytes = big ? sizes_big[i] : sizes_small[i];
    buf[i].Cpu = calloc(1, buf[i].Bytes);
    buf[i].Resource = buf[i].Cpu;
    uavs[i].Buffer = &buf[i];
    uavs[i].Offset = 0x1000;
  }
  static UINT params[64] = {};
  params[0] = 64;      /* capacity */
  params[4] = 100;     /* records at vec4 100 */
  params[6] = 2000;    /* slots at word 2000 */
  params[12] = 3000;   /* counter at word 3055 */
  UINT before = 7;
  if (gm3015) {
    params[0] = 0x249f0;
    params[4] = 0x92860;
    params[6] = 0;
    params[12] = 0;
    before = 52;
  }
  const UINT ctrw = params[12] + 55;
  *reinterpret_cast<UINT *>(static_cast<char *>(buf[4].Cpu) + 0x1000 + 4 * ctrw) = before; /* items before */
  AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS] = {};
  cbvs[1].Data = params;
  cbvs[1].Bytes = sizeof(params);
  AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS] = {};
  AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS] = {};
  AGX_D3D12_COMPUTE ours = {1}, shadow = {2};
  const HRESULT hr = AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 1, 1, 1, nullptr, argv[1],
                                          0x97efffb3u);
  printf("GATE_HR 0x%08x\n", (unsigned)hr);
  printf("AFTER_GATE live %d\n", g_live);
  /* the application continues with OUR outputs: counter = 7 + 5, records in our order */
  const UINT c = *reinterpret_cast<UINT *>(static_cast<char *>(buf[4].Cpu) + 0x1000 + 4 * ctrw);
  const UINT s0 = *reinterpret_cast<UINT *>(static_cast<char *>(buf[3].Cpu) + 0x1000 + 4 * (params[6] + before));
  printf("APP_STATE counter %u first_slot %u\n", c, s0);
  g_busy = false; /* the next dispatch's batch submitted: the deferred write can run */
  AgxD3d12OwnerK48GatePoll(&owner);
  printf("AFTER_POLL live %d\n", g_live);
  k48_gate_destroy(&owner);
  return 0;
}
