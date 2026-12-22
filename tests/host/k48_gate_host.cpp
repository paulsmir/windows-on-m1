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
struct AgxTravObs;
typedef struct AGX_D3D12_OWNER { struct AgxK48Gate *K48Gate; void *Context; struct AgxTravObs *TravObs; } AGX_D3D12_OWNER;
#define AGX_GATE_PROFILE_K48 0u
#define AGX_GATE_PROFILE_TRAV 1u
#define AGX_GATE_PROFILE_K49 2u
#define AGX_GATE_PROFILE_IMAGE 3u
static unsigned g_shader_replace_profile = AGX_GATE_PROFILE_K48;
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
static UINT g_trav_items = 5, g_trav_leaves = 3;
static HRESULT image_dispatch(const AGX_D3D12_COMPUTE *c, const AGX_D3D12_UAV *u);
static HRESULT AgxD3d12OwnerDispatch(AGX_D3D12_OWNER *, const AGX_D3D12_COMPUTE *c, const AGX_D3D12_UAV *u,
                                     const AGX_D3D12_CBV *cb, const AGX_D3D12_SRV *, const AGX_D3D12_SAMPLER *, unsigned,
                                     unsigned, unsigned, const AGX_D3D12_INDIRECT *) {
  if (u[0].Texture) return image_dispatch(c, u);
  const UINT *p = static_cast<const UINT *>(cb[1].Data);
  auto at = [&](int slot, unsigned long long byte) {
    return reinterpret_cast<UINT *>(static_cast<char *>(u[slot].Buffer->Cpu) + u[slot].Offset + byte);
  };
  if (g_shader_replace_profile == AGX_GATE_PROFILE_TRAV) { /* traversal model: records/ids/leaves appended */
    UINT *rc = at(6, 4ull * (p[5] + 31u)), *lc = at(5, 4ull * (p[5] + 8u)), *fl = at(6, 4ull * p[5]);
    for (UINT k = 0; k < g_trav_items; ++k) {
      const UINT item = c->Id == 2 ? g_trav_items - 1u - k : k;
      const UINT n = (*rc)++;
      if (n >= p[1]) { *fl |= 128u; --*rc; continue; }
      UINT *r = at(2, 16ull * p[3] + 64ull * n);
      r[0] = item; r[1] = 9u * item + p[2]; r[2] = (item << 16) | 3u; r[3] = 0u;
      for (UINT w = 4; w < 16; ++w) r[w] = 0x3f800000u + item * 64u + w; /* float rows */
      *at(3, 4ull * (p[4] + n)) = 2000u + item;
    }
    for (UINT k = 0; k < g_trav_leaves; ++k) {
      const UINT item = c->Id == 2 ? g_trav_leaves - 1u - k : k;
      const UINT j = (*lc)++;
      if (j >= p[0]) { *fl |= 4u; --*lc; continue; }
      UINT *l = at(4, 16ull * j);
      l[0] = 7u; l[1] = (item << 26) | 1u; l[2] = 2u * item; l[3] = 3u * item;
    }
    return S_OK;
  }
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
/* a texture is host memory: 2 levels (32x16, 16x8), 3 layers, 8-byte texels; every (level, layer) its own plane */
#define IMG_W 32u
#define IMG_H 16u
#define IMG_LAYERS 3u
#define IMG_BLOCK 8u
[[maybe_unused]] static bool g_bad_shape = false, g_fail_image = false, g_same_image = false, g_wrong_image = false;
static unsigned char *img_plane(const AGX_D3D12_BUFFER *b, UINT level, UINT layer) {
  return static_cast<unsigned char *>(b->Cpu) + (level * IMG_LAYERS + layer) * IMG_W * IMG_H * IMG_BLOCK;
}
typedef struct {
  const AGX_D3D12_BUFFER *Texture; unsigned Level, Layer, X, Y, Width, Height, Depth; const AGX_D3D12_BUFFER *Buffer;
  unsigned long long Offset; unsigned Pitch, SlicePitch; int ToBuffer;
} AGX_D3D12_TEXTURE_COPY;
static HRESULT AgxD3d12OwnerCopyTexture(AGX_D3D12_OWNER *, const AGX_D3D12_TEXTURE_COPY *c) {
  if (g_fail_image || c->X || c->Y || c->Depth != 1u || c->Layer >= IMG_LAYERS || c->Level > 1u ||
      c->Width != IMG_W >> c->Level || c->Height != IMG_H >> c->Level || c->Pitch < c->Width * IMG_BLOCK ||
      c->Offset + 1ull * c->Pitch * c->Height > c->Buffer->Bytes)
    return E_FAIL;
  for (UINT y = 0; y < c->Height; ++y) {
    unsigned char *t = img_plane(c->Texture, c->Level, c->Layer) + y * c->Width * IMG_BLOCK;
    unsigned char *b = static_cast<unsigned char *>(c->Buffer->Cpu) + c->Offset + y * c->Pitch;
    if (c->ToBuffer) memcpy(b, t, c->Width * IMG_BLOCK);
    else memcpy(t, b, c->Width * IMG_BLOCK);
  }
  g_busy = true;
  return S_OK;
}
struct AgxK48GateImage;
static bool k48_gate_image_shape(const AGX_D3D12_UAV &u, struct AgxK48GateImage *m);
#include "agx_d3d12_k48_gate.h"
#ifdef AGX_K48_GATE_IMAGES
static bool k48_gate_image_shape(const AGX_D3D12_UAV &u, struct AgxK48GateImage *m) {
  if (g_bad_shape) return false;
  m->Level = u.Level; m->FirstLayer = u.FirstLayer; m->Layers = u.Layers; m->Width = IMG_W >> u.Level;
  m->Height = IMG_H >> u.Level; m->Block = IMG_BLOCK; m->Format = 97u;
  return true;
}
#endif
#ifdef AGX_D3D12_TRAV_GATE_WINDOWS_H
#include "agx_d3d12_trav_observe.h"
#define GATE_NTH , 600u
#else
#define GATE_NTH
#endif

#ifdef AGX_D3D12_TRAV_GATE_WINDOWS_H
/* traversal scenarios: trav (small views, whole capture), travbig (GM-sized views, windows), travoob (UAV 6 too short
 * for the flags/counter words: refused, reason 7), travovf (record capacity reached: flag 128), travobs (observer ring) */
static int run_trav(const char *dir, const char *mode) {
  g_shader_replace_profile = AGX_GATE_PROFILE_TRAV;
  const bool big = !strcmp(mode, "travbig");
  AGX_D3D12_OWNER owner = {};
  static UINT params[16] = {};
  params[0] = 64;    /* leaf capacity */
  params[1] = 32;    /* record capacity */
  params[2] = 5;     /* node record base */
  params[3] = 100;   /* records at vec4 100 */
  params[4] = 4000;  /* ids at word 4000 */
  params[5] = 6000;  /* flags at word 6000, record counter 6031, leaf counter 6008 */
  if (!strcmp(mode, "travovf")) params[1] = 9; /* 7 before + 5 demanded > 9 */
  AGX_D3D12_BUFFER buf[7] = {};
  AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS] = {};
  for (int i = 0; i < 7; ++i) {
    buf[i].Bytes = big ? (64ull << 20) : (1u << 20);
    if (!strcmp(mode, "travoob") && i == 6) buf[i].Bytes = 0x1000 + 4ull * params[5] + 100; /* < 4 cb5 + 128 */
    buf[i].Cpu = calloc(1, buf[i].Bytes);
    buf[i].Resource = buf[i].Cpu;
    uavs[i].Buffer = &buf[i];
    uavs[i].Offset = 0x1000;
  }
  *reinterpret_cast<UINT *>(static_cast<char *>(buf[6].Cpu) + 0x1000 + 4 * (params[5] + 31)) = 7; /* records before */
  *reinterpret_cast<UINT *>(static_cast<char *>(buf[5].Cpu) + 0x1000 + 4 * (params[5] + 8)) = 2;  /* leaves before */
  AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS] = {};
  cbvs[1].Data = params;
  cbvs[1].Bytes = sizeof(params);
  AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS] = {};
  AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS] = {};
  AGX_D3D12_COMPUTE ours = {1}, shadow = {2};
  if (!strcmp(mode, "travobs")) {
    for (UINT seq = 1; seq <= 70; ++seq) {
      g_busy = false; /* the previous batches completed */
      AgxD3d12OwnerTravObserve(&owner, 0u, seq, uavs, cbvs);
      AgxD3d12OwnerDispatch(&owner, &ours, uavs, cbvs, srvs, samplers, 1, 1, 1, nullptr);
      AgxD3d12OwnerTravObserve(&owner, 1u, seq, uavs, cbvs);
    }
    g_busy = false;
    AgxD3d12OwnerTravObserve(&owner, 0u, 71u, uavs, cbvs); /* polls the full chunk */
    trav_observe_destroy(&owner);
    printf("AFTER_OBS live %d\n", g_live);
    return 0;
  }
  if (!strcmp(mode, "travnext")) { /* the in-run gate pass: two variants, then one whose synchronised read fails */
    const BOOL a = AgxD3d12OwnerK48GateNext(&owner, 0x7aa43c6cu, 1u);
    AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 12, 1, 1, nullptr, dir, 0x7aa43c6cu, 600u);
    const BOOL b = AgxD3d12OwnerK48GateNext(&owner, 0x7aa43c6cu, 2u);
    AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 12, 1, 1, nullptr, dir, 0x7aa43c6cu, 605u);
    AgxD3d12OwnerK48GateNext(&owner, 0x7aa43c6cu, 3u);
    g_fail_read = true;
    AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 12, 1, 1, nullptr, dir, 0x7aa43c6cu, 610u);
    const BOOL held = AgxD3d12OwnerK48GateNext(&owner, 0x7aa43c6cu, 4u);
    g_fail_read = false;
    g_busy = false;
    AgxD3d12OwnerK48GatePoll(&owner);
    const BOOL after = AgxD3d12OwnerK48GateNext(&owner, 0x7aa43c6cu, 4u);
    printf("NEXT %d %d held %d after %d\n", a, b, held, after);
    k48_gate_destroy(&owner);
    printf("LIVE %d\n", g_live);
    return 0;
  }
  AgxD3d12OwnerLaunchDump(&owner, 0x7aa43c6cu, 0x1234u, 600u, 12, 1, 1, uavs, cbvs);
  const HRESULT hr = AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 12, 1, 1, nullptr, dir,
                                          0x7aa43c6cu, 600u);
  printf("GATE_HR 0x%08x\n", (unsigned)hr);
  printf("AFTER_GATE live %d\n", g_live);
  const UINT rc = *reinterpret_cast<UINT *>(static_cast<char *>(buf[6].Cpu) + 0x1000 + 4 * (params[5] + 31));
  const UINT id0 = *reinterpret_cast<UINT *>(static_cast<char *>(buf[3].Cpu) + 0x1000 + 4 * (params[4] + 7));
  printf("APP_STATE records %u first_id %u\n", rc, id0);
  g_busy = false;
  AgxD3d12OwnerK48GatePoll(&owner);
  k48_gate_destroy(&owner);
  return 0;
}
#endif

/* image model: adds 1 to the first byte of every second texel of the view, so it depends on the input: a variant that ran on
 * an unrestored image would differ. The wrong variant is off in one texel of the last layer. */
static HRESULT image_dispatch(const AGX_D3D12_COMPUTE *c, const AGX_D3D12_UAV *u) {
  if (g_same_image) return S_OK;
  const UINT w = IMG_W >> u[0].Level, h = IMG_H >> u[0].Level;
  for (UINT l = 0; l < u[0].Layers; ++l)
    for (UINT p = 0; p < w * h; p += 2u) ++img_plane(u[0].Buffer, u[0].Level, u[0].FirstLayer + l)[p * IMG_BLOCK];
  if (g_wrong_image && c->Id == 2)
    img_plane(u[0].Buffer, u[0].Level, u[0].FirstLayer + u[0].Layers - 1u)[(3u * w + 5u) * IMG_BLOCK + 2u] ^= 0x40u;
  return S_OK;
}
#ifdef AGX_K48_GATE_IMAGES
/* image [wrong|same|badshape|failcopy|default]: a level 1, layers 1-2 view on u0 and a large buffer view on u1 */
static int run_image(const char *dir, const char *mode) {
  g_wrong_image = !strcmp(mode, "wrong"); g_same_image = !strcmp(mode, "same");
  g_bad_shape = !strcmp(mode, "badshape"); g_fail_image = !strcmp(mode, "failcopy");
  g_shader_replace_profile = strcmp(mode, "default") ? AGX_GATE_PROFILE_IMAGE : AGX_GATE_PROFILE_K48;
  AGX_D3D12_OWNER owner = {};
  AGX_D3D12_BUFFER tex = {}, raw = {};
  tex.Bytes = 2ull * IMG_LAYERS * IMG_W * IMG_H * IMG_BLOCK;
  tex.Resource = tex.Cpu = calloc(1, tex.Bytes);
  for (unsigned long long i = 0; i < tex.Bytes; ++i) static_cast<unsigned char *>(tex.Cpu)[i] = (unsigned char)(i * 7u);
  raw.Bytes = strcmp(mode, "default") ? 200ull << 20 : 4096ull;
  raw.Resource = raw.Cpu = calloc(1, raw.Bytes);
  AGX_D3D12_UAV uavs[AGX_D3D12_UAV_SLOTS] = {};
  uavs[0].Buffer = &tex; uavs[0].Texture = 1; uavs[0].Level = 1; uavs[0].FirstLayer = 1; uavs[0].Layers = 2;
  uavs[1].Buffer = &raw;
  AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS] = {};
  AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS] = {};
  AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS] = {};
  AGX_D3D12_COMPUTE ours = {1}, shadow = {2};
  std::string before(static_cast<char *>(tex.Cpu), tex.Bytes);
  const HRESULT hr = AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 4, 2, 1, nullptr, dir,
                                          0xbdb1944au, 7u);
  g_wrong_image = false;
  std::string after(static_cast<char *>(tex.Cpu), tex.Bytes);
  memcpy(tex.Cpu, before.data(), tex.Bytes);
  image_dispatch(&ours, uavs);
  printf("GATE_HR 0x%08x\nAPP_IMAGE_OURS %d\nAFTER_GATE live %d\n", (unsigned)hr,
         !memcmp(tex.Cpu, after.data(), tex.Bytes), g_live);
  g_busy = false;
  k48_gate_destroy(&owner);
  return 0;
}
#endif

int main(int argc, char **argv) {
  if (argc < 3) return 2;
#ifdef AGX_K48_GATE_IMAGES
  if (!strcmp(argv[2], "image")) return run_image(argv[1], argc > 3 ? argv[3] : "");
#endif
#ifdef AGX_D3D12_TRAV_GATE_WINDOWS_H
  if (!strncmp(argv[2], "trav", 4)) return run_trav(argv[1], argv[2]);
#endif
  /* gm3015: EXP3015's real params - cb[6] = cb[12] = 0 (slots and counter each at the start of their own UAV view),
   * so the counter word 55 lies inside the slots range; 52 items before, so the appended slot words cover word 55. */
  const bool gm3015 = !strcmp(argv[2], "gm3015");
  const bool big = gm3015 || !strcmp(argv[2], "big");
#ifdef AGX_D3D12_TRAV_GATE_WINDOWS_H
  if (argc > 3 && !strncmp(argv[3], "k49", 3)) g_shader_replace_profile = AGX_GATE_PROFILE_K49; /* k49, k49oob, k49obs */
#endif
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
  if (argc > 3 && !strcmp(argv[3], "k49oob")) buf[4].Bytes = 0x1000 + 4ull * ctrw + 2u; /* counter word cut by the view */
  AGX_D3D12_CBV cbvs[AGX_D3D12_CBV_SLOTS] = {};
  cbvs[1].Data = params;
  cbvs[1].Bytes = sizeof(params);
  AGX_D3D12_SRV srvs[AGX_D3D12_SRV_SLOTS] = {};
  AGX_D3D12_SAMPLER samplers[AGX_D3D12_SAMPLER_SLOTS] = {};
  AGX_D3D12_COMPUTE ours = {1}, shadow = {2};
#ifdef AGX_D3D12_TRAV_GATE_WINDOWS_H
  if (argc > 3 && !strcmp(argv[3], "k49obs")) { /* observer on the k49 words: flag cb12, counter cb12 + 55 (UAV 4) */
    for (UINT seq = 1; seq <= 64; ++seq) {
      g_busy = false;
      AgxD3d12OwnerTravObserve(&owner, 0u, seq, uavs, cbvs);
      AgxD3d12OwnerDispatch(&owner, &ours, uavs, cbvs, srvs, samplers, 1, 1, 1, nullptr);
      AgxD3d12OwnerTravObserve(&owner, 1u, seq, uavs, cbvs);
    }
    g_busy = false;
    AgxD3d12OwnerTravObserve(&owner, 0u, 65u, uavs, cbvs);
    trav_observe_destroy(&owner);
    printf("AFTER_OBS live %d\n", g_live);
    return 0;
  }
#endif
  const HRESULT hr = AgxD3d12OwnerK48Gate(&owner, &ours, &shadow, uavs, cbvs, srvs, samplers, 1, 1, 1, nullptr, argv[1],
                                          0x97efffb3u GATE_NTH);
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
