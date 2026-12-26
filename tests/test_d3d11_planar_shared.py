"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Shared NV12, P010 and P016 textures (umd_planar_share.h). Every case runs the
shipped functions; the KMD's are compiled from this tree and from older commits.

- The KMD must admit a description whose Size is larger than Pitch * Height (the
  chroma rows), keep it byte for byte, and never class it as a scan-out surface.
- The allocation must hold both planes as Mesa lays them out: a layout larger than
  Size fails every creation, a smaller Size lets chroma run past the allocation.
- An opener accepts exactly what a creator describes. Every changed field, and a
  planar format paired with 32-bit storage or the reverse, is refused: otherwise
  another process's data decides where the GPU reads and writes.
- 32-bit formats keep their path, and D3D12's opener refuses a planar resource.
- A refused or failed open reports under the name "OpenResource" (only then does
  the device live on), releases what it made, and drops the planes before the
  allocation that they lie in.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_dxbc_to_nir import local_tree, host_flags

ROOT = Path(__file__).resolve().parents[1]
AGX = ROOT / 'drivers/apple-agx'
KMD = AGX / 'render-admission'
WARN = ['-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def run(case, command):
    done = subprocess.run([str(c) for c in command], capture_output=True, text=True)
    case.assertEqual(done.returncode, 0, (done.stdout + done.stderr)[-5000:])
    return done.stdout


def block(text, signature):
    """A definition at the start of a line, up to its closing brace in column 0."""
    start = text.index(signature)
    return text[start:text.index('\n}', start) + 2] + '\n'


KMD_CASES = r'''
#include "umd_planar_share.h"
#include "render_win32_transport.h"
#include <assert.h>
#include <string.h>
int main(void) {
  static const unsigned formats[] = {103u, 104u, 105u};
  static const unsigned sizes[][2] = {{2,2},{16,16},{34,18},{720,576},{1920,1080},{1366,768},{3840,2160},{8192,8192}};
  for (unsigned f = 0; f < 3; ++f) for (unsigned s = 0; s < sizeof(sizes)/sizeof(sizes[0]); ++s) {
    const unsigned width = sizes[s][0], height = sizes[s][1];
    ADMISSION_ALLOCATION_DESCRIPTION made, seen;
    assert(AdmissionUmdPlanarDescribe(formats[f], width, height, &made));
    const unsigned long long luma = (unsigned long long)made.Pitch * height;
    assert(made.Size > luma && made.Size >= luma + luma / 2u);
    /* DxgkDdiCreateAllocation */
    unsigned class_id = 0, flags = 0;
    memset(&seen, 0, sizeof(seen));
    assert(AdmissionWin32AllocationCreateValidateEx(&made, sizeof(made), &seen, &class_id, &flags,
                                                    1ull << 30) == AdmissionWin32TransportSuccess);
    assert(!memcmp(&seen, &made, sizeof(made)));
    unsigned long long pages = 0;
    assert(AdmissionAllocationAlign64K(seen.Size, &pages) && pages >= made.Size);
    assert(!AdmissionAllocationDisplayClass(seen.Type, seen.BytesPerPixel, seen.CpuVisible));
#ifdef HAS_STAGING
    assert(!AdmissionAllocationPresentStaging(&seen));
#endif
    ADMISSION_ALLOCATION_OBJECT object;
    memset(&object, 0, sizeof(object));
    assert(AdmissionAllocationCreate(&seen, &object));
    assert(!memcmp(&object.Description, &made, sizeof(made)));
    assert(AdmissionAllocationOpen(&object) && AdmissionAllocationOpen(&object));
    assert(AdmissionAllocationClose(&object) && AdmissionAllocationClose(&object));
    assert(AdmissionAllocationDestroy(&object));
    ADMISSION_PRESENT_RESOURCE_DATA data = {ADMISSION_PRESENT_RESOURCE_MAGIC, 4u, sizeof(data),
        4u /* ADMISSION_PRESENT_RESOURCE_POOL */, formats[f], 0u, 0u};
    assert(!!AdmissionPresentResourceDataValid(&data) == HAS_POOL);
    assert(AdmissionPresentationSizeCheck(width, height, made.Size, 1ull << 30) == ADMISSION_PRESENTATION_SIZE_OK);
  }
  return 0;
}
'''

UMD_SHIM = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
using UINT = unsigned; using BOOLEAN = int;
#define TRUE 1
#define FALSE 0
#define ZeroMemory(p, n) memset(p, 0, n)
#define D3D10DDIRESOURCE_TEXTURE2D 3u
#define D3D10_DDI_USAGE_DEFAULT 0u
#define D3D10_DDI_BIND_PRESENT 128u
#define D3D10_DDI_RESOURCE_MISC_SHARED 2u
#define D3DKMDT_GDISURFACE_TEXTURE 1u
#define DXGI_FORMAT_R8G8B8A8_UNORM 28u
#define DXGI_FORMAT_B8G8R8A8_UNORM 87u
#define DXGI_FORMAT_B8G8R8A8_UNORM_SRGB 91u
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DDDIFMT_X8R8G8B8 22u
#define D3DDDIFMT_A8B8G8R8 32u
#define D3DDDIFMT_X8B8G8R8 33u
struct Mip { unsigned TexelWidth, TexelHeight, TexelDepth; };
struct D3D11DDIARG_CREATERESOURCE {
  Mip *pMipInfoList; unsigned ResourceDimension, Format, MipLevels, ArraySize, BindFlags;
  unsigned Usage, MapFlags, MiscFlags; struct { unsigned Count, Quality; } SampleDesc;
  void *pInitialDataUP; void *pPrimaryDesc;
};
#include "agx_d3d12_shared_open.h"
#include "direct_flip_contract.h"
#include "umd_planar_share.h"
static unsigned PrimaryCalls, StorageCalls;
static BOOLEAN AdmissionUmdDescribePrimary(const D3D11DDIARG_CREATERESOURCE *,
                                           ADMISSION_UMD_DIRECT_FLIP_RESOURCE *) { ++PrimaryCalls; return TRUE; }
static BOOLEAN AdmissionUmdSharedFormatStorage(UINT format, UINT storage) {
  ++StorageCalls; return (format == 87u && storage == 21u) || (format == 28u && storage == 32u) ||
                         (format == 88u && storage == 22u); }
'''

UMD_CASES = r'''
int main() {
  Mip mip = {1920, 1080, 1};
  D3D11DDIARG_CREATERESOURCE good = {};
  good.pMipInfoList = &mip; good.ResourceDimension = 3; good.Format = 103; good.BindFlags = 8 | 32;
  good.MipLevels = good.ArraySize = good.SampleDesc.Count = 1; good.MiscFlags = 2;
  for (unsigned format : {103u, 104u, 105u}) {
    auto create = good; create.Format = format;
    ADMISSION_UMD_DIRECT_FLIP_RESOURCE made = {};
    assert(AdmissionUmdDescribeShared(&create, &made) && !PrimaryCalls);
    assert(!made.Displayable && made.Linear == 1u && made.Allocation.Pitch % 64u == 0u);
    ADMISSION_PRESENT_RESOURCE_DATA data = {ADMISSION_PRESENT_RESOURCE_MAGIC, 4u, sizeof(data),
        ADMISSION_PRESENT_RESOURCE_POOL, format, 0u, 0u};
    assert(AdmissionUmdOpenedStorage(&data, &made.Allocation));
    AgxD3d12SharedDescription parsed = {};
    assert(!AgxD3d12DecodeShared(&data, sizeof(data), &made.Allocation, sizeof(made.Allocation), &parsed));
    /* no resource data, another format's name, or any other field value */
    assert(!AdmissionUmdOpenedStorage(nullptr, &made.Allocation));
    for (unsigned other : {0u, 28u, 87u, 88u, 103u, 104u, 105u, 106u}) {
      auto named = data; named.Format = other;
      if (other != format) assert(!AdmissionUmdOpenedStorage(&named, &made.Allocation));
    }
    for (unsigned word = 0; word < sizeof(made.Allocation) / 4u; ++word)
      for (int step : {-64, -2, -1, 1, 2, 64, 128}) {
        auto bad = made.Allocation; unsigned value;
        memcpy(&value, (char *)&bad + word * 4u, 4u); value += (unsigned)step;
        memcpy((char *)&bad + word * 4u, &value, 4u);
        /* another valid size is refused too, unless Pitch and Size agree with it */
        if (AdmissionUmdOpenedStorage(&data, &bad)) {
          ADMISSION_ALLOCATION_DESCRIPTION again;
          assert(AdmissionUmdPlanarDescribe(format, bad.Width, bad.Height, &again) &&
                 !memcmp(&again, &bad, sizeof(bad)));
        }
      }
    /* a planar name over 32-bit storage */
    ADMISSION_ALLOCATION_DESCRIPTION bgra = {};
    assert(AdmissionAllocationDescribe(64, 64, 4, 1, 21, 0, &bgra));
    assert(!AdmissionUmdOpenedStorage(&data, &bgra));
  }
  /* what a shared planar texture cannot be */
  ADMISSION_UMD_DIRECT_FLIP_RESOURCE made = {};
  auto refused = [&](auto change) { auto c = good; change(c); return !AdmissionUmdDescribeShared(&c, &made); };
  assert(refused([](auto &c) { c.MiscFlags = 0; }) && refused([](auto &c) { c.MiscFlags = 2 | 8; }));
  assert(refused([](auto &c) { c.Usage = 2; }) && refused([](auto &c) { c.MapFlags = 1; }));
  assert(refused([](auto &c) { c.MipLevels = 2; }) && refused([](auto &c) { c.ArraySize = 2; }));
  assert(refused([](auto &c) { c.SampleDesc.Count = 4; }) && refused([](auto &c) { c.BindFlags |= 128; }));
  assert(refused([](auto &c) { c.pPrimaryDesc = &c; }) && refused([](auto &c) { c.pMipInfoList = nullptr; }));
  Mip odd = {1919, 1080, 1}, tall = {1920, 1081, 1}, wide = {8194, 16, 1}, none = {0, 0, 1};
  for (Mip *size : {&odd, &tall, &wide, &none})
    assert(refused([&](auto &c) { c.pMipInfoList = size; }));
  /* every other format keeps its path */
  assert(!PrimaryCalls && !StorageCalls);
  auto bgra = good; bgra.Format = 87;
  assert(AdmissionUmdDescribeShared(&bgra, &made) && PrimaryCalls == 1u);
  ADMISSION_ALLOCATION_DESCRIPTION storage = {};
  ADMISSION_PRESENT_RESOURCE_DATA data = {ADMISSION_PRESENT_RESOURCE_MAGIC, 4u, sizeof(data), 0u, 87u, 0u, 0u};
  for (unsigned format : {21u, 22u, 32u, 33u, 24u}) {
    assert(AdmissionAllocationDescribe(64, 64, 4, 1, format, 0, &storage));
    data.Flags = 0u; data.Format = 87u;
    assert(!!AdmissionUmdOpenedStorage(&data, &storage) == (format == 21u));
    data.Format = 0u;
    assert(!!AdmissionUmdOpenedStorage(&data, &storage) == (format == 21u || format == 32u));
    assert(!!AdmissionUmdOpenedStorage(nullptr, &storage) == (format == 21u || format == 32u));
    data.Flags = ADMISSION_PRESENT_RESOURCE_GDI; data.Format = 88u;
    assert(!!AdmissionUmdOpenedStorage(&data, &storage) == (format == 22u));
  }
  storage.Format = 21u; storage.BytesPerPixel = 2u;
  assert(!AdmissionUmdOpenedStorage(nullptr, &storage));
}
'''

IMPORT_SHIM = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "pipe/p_state.h"
#include "util/u_inlines.h"
#include "util/bitset.h"
#include "util/format/u_format.h"
#include "asahi/layout/layout.h"
#include "drm-uapi/drm_fourcc.h"
#include "umd_planar_share.h"
#include <stdlib.h>
typedef uint32_t APPLE_AGX_U32; typedef uint64_t APPLE_AGX_U64;
typedef struct { struct { APPLE_AGX_U64 Bytes, Generation; } Transport; } AGX_WIN32_SCREEN_BUFFER;
typedef struct { struct { APPLE_AGX_U64 Generation; } Buffers; int Failed; } AGX_WIN32_ASAHI_BACKEND;
/* the fields of agx_state.h's agx_resource that the function sets */
struct agx_bo { int unused; };
struct agx_resource { struct pipe_resource base; uint64_t modifier; struct agx_bo *bo;
  BITSET_DECLARE(data_valid, PIPE_MAX_TEXTURE_LEVELS); struct ail_layout layout; };
struct test_device { AGX_WIN32_ASAHI_BACKEND *windows_private; };
#ifndef PIPE_RESOURCE_FLAG_UNMAPPABLE
#define PIPE_RESOURCE_FLAG_UNMAPPABLE PIPE_RESOURCE_FLAG_DRV_PRIV
#endif
static AGX_WIN32_ASAHI_BACKEND backend; static struct test_device device = {&backend};
static struct agx_bo bo; static int references, imports, refuse;
#define agx_device(screen) ((void)(screen), &device)
#define agx_bo_reference(b) ((void)(b), (void)++references)
#define agx_bo_unreference(d, b) ((void)(d), (void)(b), (void)--references)
static struct agx_bo *AgxWin32AsahiImportBo(AGX_WIN32_ASAHI_BACKEND *b, const AGX_WIN32_SCREEN_BUFFER *s,
                                            const char *label) {
  (void)b; (void)s; (void)label; ++imports; if (refuse) return NULL; ++references; return &bo; }
'''

IMPORT_CASES = r'''
int main(void) {
  static char screen;
  static const unsigned formats[] = {103u, 104u, 105u};
  static const enum pipe_format want[2][2] = {{PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R8G8_UNORM},
                                              {PIPE_FORMAT_R16_UNORM, PIPE_FORMAT_R16G16_UNORM}};
  for (unsigned f = 0; f < 3; ++f) for (unsigned w = 2; w <= 8192; w = w < 200 ? w + 2 : w * 2 - 130)
  for (unsigned h = 2; h <= 8192; h = h < 40 ? h + 2 : h * 2 - 6) {
    ADMISSION_ALLOCATION_DESCRIPTION d;
    assert(AdmissionUmdPlanarDescribe(formats[f], w, h, &d));
    AGX_WIN32_SCREEN_BUFFER buffer = {{d.Size, 0}};
    struct pipe_resource *planes[2]; references = imports = 0;
    assert(AgxWin32AsahiImportLinearPlanes((struct pipe_screen *)&screen, &buffer, w, h, d.Pitch, d.Size,
                                           d.BytesPerPixel, planes));
    assert(imports == 1 && references == 2);
    uint64_t end = 0;
    for (unsigned p = 0; p < 2; ++p) {
      struct agx_resource *r = (struct agx_resource *)planes[p];
      const uint64_t start = ail_get_layer_level_B(&r->layout, 0, 0);
      assert(r->bo == &bo && r->base.format == want[d.BytesPerPixel - 1][p]);
      assert(r->base.width0 == w >> p && r->base.height0 == h >> p);
      assert(start == (p ? (uint64_t)d.Pitch * h : 0) && start >= end);
      assert(ail_get_linear_stride_B(&r->layout, 0) == d.Pitch);
      end = start + (uint64_t)d.Pitch * (h >> p);
      assert(end <= d.Size && r->layout.size_B <= d.Size);
      /* the shader image and render target descriptors take 16-byte aligned bases */
      assert(start % 128 == 0 && !r->layout.compressed && BITSET_TEST(r->data_valid, 0));
      assert(r->base.flags & PIPE_RESOURCE_FLAG_UNMAPPABLE);
    }
    free(planes[0]); free(planes[1]);
  }
  ADMISSION_ALLOCATION_DESCRIPTION d; struct pipe_resource *planes[2];
  assert(AdmissionUmdPlanarDescribe(103u, 64, 64, &d));
  AGX_WIN32_SCREEN_BUFFER buffer = {{d.Size, 0}};
#define IMPORT(w, h, pitch, bytes, luma) AgxWin32AsahiImportLinearPlanes((struct pipe_screen *)&screen, &buffer, w, h, pitch, bytes, luma, planes)
  references = 0;
  assert(!IMPORT(64, 64, 48, d.Size, 1) && !IMPORT(64, 64, 72, d.Size, 1) && !IMPORT(63, 64, 64, d.Size, 1));
  assert(!IMPORT(64, 64, 64, d.Size + 128, 1) && !IMPORT(64, 64, 64, d.Size, 4) && !IMPORT(64, 64, 128, d.Size, 1));
  refuse = 1; assert(!IMPORT(64, 64, 64, d.Size, 1)); refuse = 0;
  backend.Failed = 1; assert(!IMPORT(64, 64, 64, d.Size, 1)); backend.Failed = 0;
  assert(references == 0 && !planes[0] && !planes[1]);
  puts("planes: PASS");
  return 0;
}
'''

LAYER_SHIM = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#define APIENTRY
using UINT = unsigned; using BOOL = int; using HRESULT = int; using LONG = int; using VOID = void;
using ULONG = unsigned; using ULONGLONG = unsigned long long; using ULONG_PTR = uintptr_t; using SIZE_T = size_t;
constexpr HRESULT S_OK = 0, E_OUTOFMEMORY = (int)0x8007000e, E_NOTIMPL = (int)0x80004001, E_INVALIDARG = (int)0x80070057;
#define FAILED(x) ((x) < 0)
#define SUCCEEDED(x) ((x) >= 0)
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN = 0, DXGI_FORMAT_R16G16_TYPELESS = 33, DXGI_FORMAT_R8G8_TYPELESS = 48,
  DXGI_FORMAT_R16_TYPELESS = 53, DXGI_FORMAT_R8_TYPELESS = 60, DXGI_FORMAT_NV12 = 103, DXGI_FORMAT_P010 = 104, DXGI_FORMAT_P016 = 105 };
#define D3D10_DDI_USAGE_DEFAULT 0u
#define D3D10_DDI_BIND_SHADER_RESOURCE 8u
#define D3D10_DDI_BIND_RENDER_TARGET 32u
#define D3D11_DDI_BIND_UNORDERED_ACCESS 256u
#define D3D11_DDI_BIND_VIDEO_ENCODER 1024u
struct D3D10DDI_HDEVICE { void *pDrvPrivate; };
struct D3D10DDI_HRESOURCE { void *pDrvPrivate; };
struct D3D10DDI_HRTRESOURCE { void *handle; };
struct D3D10_DDI_BOX;
struct Mip { UINT TexelWidth, TexelHeight; };
struct Initial { const void *pSysMem; UINT SysMemPitch; };
struct D3D11DDIARG_CREATERESOURCE { Mip *pMipInfoList; DXGI_FORMAT Format; UINT BindFlags; Initial *pInitialDataUP; };
struct D3D10DDIARG_OPENRESOURCE { DXGI_FORMAT Named; UINT NumAllocations; };
struct pipe_transfer;
struct pipe_resource { int references; unsigned width0, height0; };
struct Presentation { pipe_resource planes[2]; };
struct AgxPlanar;
struct Resource { void *owner_device; ULONGLONG owner_cookie; ULONG device_generation; Presentation *presentation;
  AgxPlanar *agx_planar; UINT usage, bind_flags; UINT MipLevels, NumSubResources; DXGI_FORMAT Format;
  pipe_resource *resource; pipe_transfer **transfers; };
struct Device { void *windows; };
#include "agx_video_math.h"
struct AgxPlanarMap { uint8_t *client; };
struct AgxPlanar { Resource outer; Resource plane[2]; agx_video_planes layout; AgxPlanarMap *maps; };
static Device *CastDevice(D3D10DDI_HDEVICE h) { return (Device *)h.pDrvPrivate; }
static void pipe_resource_reference(pipe_resource **p, pipe_resource *r) {
  if (r) ++r->references; if (*p) --(*p)->references; *p = r; }
static std::string log_; static HRESULT windows_result; static bool enabled = true, sharing = true, identity = true;
static int live; static HRESULT error; static std::string origin_;
static HRESULT make(Presentation **out) { if (FAILED(windows_result)) return windows_result;
  *out = new Presentation{{{1, 64, 32}, {1, 32, 16}}}; ++live; return S_OK; }
static HRESULT AgxD3d10WindowsPlanarCreate(void *, const D3D11DDIARG_CREATERESOURCE *a, D3D10DDI_HRTRESOURCE, Presentation **out) {
  assert(!a->pInitialDataUP); return make(out); }
static HRESULT AgxD3d10WindowsPlanarOpen(void *, const D3D10DDIARG_OPENRESOURCE *, D3D10DDI_HRTRESOURCE, Presentation **out) { return make(out); }
static HRESULT AgxD3d10WindowsPresentationDestroy(void *, Presentation **p) {
  assert((*p)->planes[0].references == 1 && (*p)->planes[1].references == 1); /* only the record's own */
  log_ += "D"; delete *p; *p = nullptr; --live; return S_OK; }
static pipe_resource *AgxD3d10WindowsPlanarPlane(Presentation *p, UINT i) { return p ? &p->planes[i] : nullptr; }
static DXGI_FORMAT AgxD3d10WindowsPlanarOpened(const D3D10DDIARG_OPENRESOURCE *a) { return a->Named; }
static BOOL AgxD3d10WindowsIdentity(void *, ULONGLONG *c, ULONG *g) { *c = 7; *g = 9; return identity; }
static void AgxD3d10WindowsDiagnostic(const char *, HRESULT, const UINT *, UINT) {}
static void AgxD3d11Receipt(volatile LONG *, const char *, const UINT *, UINT) {}
static bool AgxD3d11PlanarEnabled() { return enabled; }
static bool planar_sharing() { return sharing; }
static void AgxSetErrorWithOrigin(D3D10DDI_HDEVICE, HRESULT hr, const char *origin, int) { error = hr; origin_ = origin; }
#define SetError(d, hr) AgxSetErrorWithOrigin(d, hr, __func__, __LINE__)
static struct { void (*pfnOpenResource)(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *, D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE);
  SIZE_T (*pfnCalcPrivateOpenedResourceSize)(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *);
  void (*pfnDestroyResource)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE); } inner = {
  [](D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *, D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE) { log_ += "o"; },
  [](D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *) -> SIZE_T { return 1; },
  [](D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE h) { Resource *r = (Resource *)h.pDrvPrivate; log_ += "p";
    free(r->transfers); pipe_resource_reference(&r->resource, nullptr); } };
static void APIENTRY UpdateSubresourcePlanar(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE h, UINT, const D3D10_DDI_BOX *,
                                             const VOID *data, UINT row, UINT) {
  assert(((AgxPlanar *)h.pDrvPrivate)->outer.agx_planar && data && row == 64); log_ += "u"; }
'''

LAYER_CASES = r'''
int main() {
  Device device = {&device}; D3D10DDI_HDEVICE h = {&device}; D3D10DDI_HRTRESOURCE rt = {&device};
  AgxPlanar storage; D3D10DDI_HRESOURCE r = {&storage};
  D3D10DDIARG_OPENRESOURCE open = {DXGI_FORMAT_UNKNOWN, 1};
  OpenResourcePlanar(h, &open, r, rt); assert(log_ == "o"); log_.clear(); /* any other resource */
  assert(CalcPrivateOpenedResourceSizePlanar(h, &open) == 1);
  open.Named = DXGI_FORMAT_P010; assert(CalcPrivateOpenedResourceSizePlanar(h, &open) == sizeof(AgxPlanar));
  memset(&storage, 0xcc, sizeof(storage)); /* the runtime does not clear it */
  OpenResourcePlanar(h, &open, r, rt);
  assert(!error && live == 1 && storage.outer.agx_planar == &storage && !storage.outer.resource);
  assert(storage.outer.presentation && storage.outer.owner_device == &device && storage.outer.NumSubResources == 1);
  for (int p = 0; p < 2; ++p) {
    const Resource &plane = storage.plane[p];
    assert(plane.resource == &storage.outer.presentation->planes[p] && plane.resource->references == 2);
    assert(plane.Format == (p ? DXGI_FORMAT_R16G16_TYPELESS : DXGI_FORMAT_R16_TYPELESS) && plane.transfers);
    assert(!plane.presentation && plane.owner_device == &device && plane.owner_cookie == 7 && plane.device_generation == 9);
  }
  planar_release(h, &storage); assert(log_ == "ppD" && !live); log_.clear();

  auto refused = [&](HRESULT hr) { memset(&storage, 0xcc, sizeof(storage)); error = 0;
    OpenResourcePlanar(h, &open, r, rt);
    return error == hr && origin_ == "OpenResource" && !live && !storage.outer.presentation; };
  sharing = false; assert(refused(E_NOTIMPL)); sharing = true;
  enabled = false; assert(refused(E_NOTIMPL)); enabled = true;
  windows_result = E_INVALIDARG; assert(refused(E_INVALIDARG)); windows_result = S_OK;
  assert(log_.empty());
  identity = false; assert(refused(E_OUTOFMEMORY) && log_ == "D"); identity = true; log_.clear();

  Mip mip = {64, 32}; Initial initial = {&mip, 64};
  D3D11DDIARG_CREATERESOURCE create = {&mip, DXGI_FORMAT_NV12, 8u | 1024u, &initial};
  memset(&storage, 0, sizeof(storage)); error = 0;
  create_shared_planar(h, &create, r, rt);
  assert(!error && live == 1 && log_ == "u" && storage.plane[0].bind_flags == 8u && storage.outer.bind_flags == (8u | 1024u));
  assert(storage.plane[0].Format == DXGI_FORMAT_R8_TYPELESS && storage.plane[1].Format == DXGI_FORMAT_R8G8_TYPELESS);
  planar_release(h, &storage); assert(log_ == "uppD" && !live);
  windows_result = E_OUTOFMEMORY; memset(&storage, 0, sizeof(storage));
  create_shared_planar(h, &create, r, rt);
  assert(error == E_OUTOFMEMORY && !origin_.compare(0, 7, "create_") && !live);
}
'''


class PlanarShared(unittest.TestCase):
    def kmd(self, include, sources, *defines):
        with tempfile.TemporaryDirectory(prefix='planar-kmd-') as tmp:
            case, exe = Path(tmp) / 'case.c', Path(tmp) / 'case'
            case.write_text(KMD_CASES)
            shared = AGX / 'shared/include'
            run(self, ['clang', '-std=c11', *WARN, *defines, '-I', include, '-I', shared,
                       '-I', KMD / 'umd/include', '-I', AGX / 'mesa/winsys', case, *sources, '-o', exe])
            run(self, [exe])

    def test_the_kmd_admits_the_description(self):
        self.kmd(KMD / 'include', [KMD / 'src/render_allocation.c', KMD / 'src/render_win32_transport.c'],
                 '-DHAS_POOL=1', '-DHAS_STAGING')

    def test_older_kmds_admit_the_description(self):
        """Their own sources, from git. 3119 knows no ADMISSION_PRESENT_RESOURCE_POOL: it admits the
        description but refuses the resource data, so creation fails there without harm."""
        for commit, pool in (('32fad72072b50f7cc1502abc8a576c3e0f591a63', 0),
                             ('25bd4101bff1925da71c1026a53974032cb79399', 1)):
            with self.subTest(commit=commit), tempfile.TemporaryDirectory(prefix='planar-old-') as tmp:
                old = Path(tmp)
                names = subprocess.run(['git', '-C', str(ROOT), 'ls-tree', '--name-only', commit,
                                        'drivers/apple-agx/render-admission/include/'], capture_output=True, text=True)
                if names.returncode:
                    self.skipTest('no git history')
                for name in names.stdout.split() + ['drivers/apple-agx/render-admission/src/render_allocation.c',
                                                    'drivers/apple-agx/render-admission/src/render_win32_transport.c']:
                    (old / Path(name).name).write_bytes(
                        subprocess.check_output(['git', '-C', str(ROOT), 'show', '%s:%s' % (commit, name)]))
                self.kmd(old, [old / 'render_allocation.c', old / 'render_win32_transport.c'], '-DHAS_POOL=%d' % pool)

    def test_openers_take_exactly_what_creators_describe(self):
        text = (KMD / 'umd/src/umd.c').read_text()
        body = ''.join(block(text, 'static BOOLEAN %s(' % name) for name in (
            'AdmissionUmdDescribePlanar', 'AdmissionUmdDescribeShared', 'AdmissionUmdOpenedStorage'))
        self.assertIn('!AdmissionUmdDescribeShared(CreateResource, &description)', text)
        self.assertIn('!AdmissionUmdOpenedStorage(resourceData, description)', text)
        with tempfile.TemporaryDirectory(prefix='planar-umd-') as tmp:
            case, exe, obj = Path(tmp) / 'case.cpp', Path(tmp) / 'case', Path(tmp) / 'a.o'
            case.write_text(UMD_SHIM + body + UMD_CASES)
            run(self, ['clang', '-std=c11', *WARN, '-I', KMD / 'include', '-c', KMD / 'src/render_allocation.c', '-o', obj])
            run(self, ['clang++', '-std=c++17', *WARN, '-I', KMD / 'include', '-I', KMD / 'umd/include',
                       '-I', AGX / 'd3d12', case, obj, '-o', exe])
            run(self, [exe])

    def test_both_planes_lie_in_the_allocation_as_mesa_lays_them_out(self):
        mesa, build = local_tree('reference', 'mesa'), local_tree('accelerated-desktop-ad03', 'mesa-build')
        if not mesa or not build:
            self.skipTest('pinned Mesa/host AIL unavailable')
        body = block((AGX / 'mesa/winsys/agx_win32_asahi_scene.c').read_text(), 'int AgxWin32AsahiImportLinearPlanes(')
        libs = [build / p for p in ('src/asahi/layout/libasahi_layout.a', 'src/util/libmesa_util.a',
                                    'src/util/libmesa_util_simd.a', 'src/c11/impl/libmesa_util_c11.a',
                                    'src/util/blake3/libblake3.a')]
        with tempfile.TemporaryDirectory(prefix='planar-ail-') as tmp:
            case, exe, obj = Path(tmp) / 'case.c', Path(tmp) / 'case', Path(tmp) / 'a.o'
            case.write_text(IMPORT_SHIM + body + IMPORT_CASES)
            run(self, ['clang', '-std=c11', '-I', KMD / 'include', '-c', KMD / 'src/render_allocation.c', '-o', obj])
            run(self, [os.environ.get('CC', 'clang'), '-std=c11', '-g', '-UNDEBUG', *host_flags(build),
                       '-I', mesa / 'src', '-I', mesa / 'include', '-I', build / 'src',
                       '-I', mesa / 'src/gallium/include', '-I', mesa / 'src/gallium/auxiliary',
                       '-I', KMD / 'include', '-I', KMD / 'umd/include', case, obj, '-o', exe, *libs,
                       '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread'])
            self.assertIn('planes: PASS', run(self, [exe]))

    def test_open_and_create_attach_and_release_the_planes(self):
        text = (AGX / 'mesa/d3d11/agx_d3d11_planar.cpp').read_text()
        body = re.search(r'^const DXGI_FORMAT plane_formats.*?;\n', text, re.S | re.M).group(0)
        parts = {name: block(text, sig) for name, sig in (
            ('refuse', 'void\nrefuse_from('), ('component', 'UINT\nplanar_component('),
            ('handle', 'D3D10DDI_HRESOURCE\nplane_handle('), ('release', 'void\nplanar_release('),
            ('attach', 'bool\nplanar_attach('), ('create', 'void\ncreate_shared_planar('),
            ('size', 'SIZE_T APIENTRY\nCalcPrivateOpenedResourceSizePlanar('),
            ('open', 'void APIENTRY\nOpenResourcePlanar('))}
        body = ''.join('static ' + parts[n] for n in ('refuse', 'component', 'handle', 'release')) + body + \
               ''.join('static ' + parts[n] for n in ('attach', 'create', 'size', 'open'))
        with tempfile.TemporaryDirectory(prefix='planar-layer-') as tmp:
            case, exe = Path(tmp) / 'case.cpp', Path(tmp) / 'case'
            case.write_text(LAYER_SHIM + body + LAYER_CASES)
            run(self, ['clang++', '-std=c++17', '-g', '-Wall', '-Werror', '-Wno-unused-function',
                       '-fsanitize=address,undefined', '-I', AGX / 'mesa/d3d11', case, '-o', exe])
            run(self, [exe])


if __name__ == '__main__':
    unittest.main()
