"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A refused CreateResource or OpenResource must cost the program that one call.
The runtime removes the device for every code but E_OUTOFMEMORY and a removed
device. AgxCreateRefusal cares for that in the frontend, but the presentation
layer below it (umd.c) reported its own raw E_INVALIDARG to the runtime first:
a shared NV12 texture wider than 8192, or a shared resource with a foreign
description, removed the device. Here the shipped code runs from the D3D11 entry
down to the runtime's own pfnSetErrorCb, and the callback judges every code.
"""
import re
import tempfile
import unittest
from pathlib import Path

from test_d3d11_planar_shared import AGX, KMD, ROOT, block, run

SHIM = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <initializer_list>
#define APIENTRY
#define VOID void
using UINT = unsigned; using BOOL = int; using BOOLEAN = int; using HRESULT = int; using LONG = int;
using ULONG = unsigned; using ULONGLONG = unsigned long long; using ULONG_PTR = uintptr_t; using SIZE_T = size_t;
using HANDLE = void *; using D3DKMT_HANDLE = unsigned; using PCSTR = const char *; using APPLE_AGX_U64 = uint64_t;
constexpr HRESULT S_OK = 0, E_OUTOFMEMORY = (int)0x8007000e, E_NOTIMPL = (int)0x80004001,
  E_INVALIDARG = (int)0x80070057, E_FAIL = (int)0x80004005, REMOVED = (int)0x887a0005;
#define TRUE 1
#define FALSE 0
#define FAILED(x) ((x) < 0)
#define SUCCEEDED(x) ((x) >= 0)
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define ZeroMemory(p, n) memset(p, 0, n)
#define HEAP_ZERO_MEMORY 0
#define GetProcessHeap() 0
#define HeapAlloc(h, f, n) calloc(1, n)
#define HeapFree(h, f, p) free(p)
#define _ReturnAddress() __builtin_return_address(0)
static char __ImageBase;
enum DXGI_FORMAT { DXGI_FORMAT_UNKNOWN = 0, DXGI_FORMAT_R8G8B8A8_UNORM = 28, DXGI_FORMAT_R16G16_TYPELESS = 33,
  DXGI_FORMAT_R8G8_TYPELESS = 48, DXGI_FORMAT_R16_TYPELESS = 53, DXGI_FORMAT_R8_TYPELESS = 60, DXGI_FORMAT_A8_UNORM = 65,
  DXGI_FORMAT_B8G8R8A8_UNORM = 87, DXGI_FORMAT_B8G8R8X8_UNORM = 88, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB = 91,
  DXGI_FORMAT_NV12 = 103, DXGI_FORMAT_P010 = 104, DXGI_FORMAT_P016 = 105 };
#define D3D10DDIRESOURCE_TEXTURE2D 3u
#define D3D10_DDI_USAGE_DEFAULT 0u
#define D3D10_DDI_BIND_SHADER_RESOURCE 8u
#define D3D10_DDI_BIND_RENDER_TARGET 32u
#define D3D10_DDI_BIND_PRESENT 128u
#define D3D11_DDI_BIND_UNORDERED_ACCESS 256u
#define D3D11_DDI_BIND_VIDEO_ENCODER 1024u
#define D3D10_DDI_RESOURCE_MISC_SHARED 2u
#define D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT 8u
#define D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE 0x20000u
#define D3DKMDT_GDISURFACE_TEXTURE 1u
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DDDIFMT_X8R8G8B8 22u
#define D3DDDIFMT_A8B8G8R8 32u
#define D3DDDIFMT_X8B8G8R8 33u
struct D3D10DDI_HDEVICE { void *pDrvPrivate; }; struct D3D10DDI_HRESOURCE { void *pDrvPrivate; };
struct D3D10DDI_HRTRESOURCE { void *handle; }; struct D3D10DDI_HRTCORELAYER { void *handle; };
struct D3D10DDI_HKMRESOURCE { unsigned handle; }; struct D3D10DDI_HRTDEVICE { void *handle; };
struct D3D10_DDI_BOX;
struct D3D10DDI_MIPINFO { UINT TexelWidth, TexelHeight, TexelDepth, PhysicalWidth, PhysicalHeight, PhysicalDepth; };
struct D3D10_DDIARG_SUBRESOURCE_UP { void *pSysMem; UINT SysMemPitch, SysMemSlicePitch; };
struct DXGI_DDI_PRIMARY_DESC { UINT Flags, VidPnSourceId; struct { UINT Width, Height, Format;
  struct { UINT Numerator, Denominator; } RefreshRate; UINT ScanlineOrdering, Rotation, Scaling; } ModeDesc; UINT DriverFlags; };
struct D3D11DDIARG_CREATERESOURCE { const D3D10DDI_MIPINFO *pMipInfoList; const D3D10_DDIARG_SUBRESOURCE_UP *pInitialDataUP;
  UINT ResourceDimension, Usage, BindFlags, MapFlags, MiscFlags; DXGI_FORMAT Format; struct { UINT Count, Quality; } SampleDesc;
  UINT MipLevels, ArraySize; DXGI_DDI_PRIMARY_DESC *pPrimaryDesc; UINT ByteStride; };
struct D3DDDI_OPENALLOCATIONINFO { D3DKMT_HANDLE hAllocation; const void *pPrivateDriverData; UINT PrivateDriverDataSize; };
struct D3D10DDIARG_OPENRESOURCE { UINT NumAllocations; D3DDDI_OPENALLOCATIONINFO *pOpenAllocationInfo;
  D3D10DDI_HKMRESOURCE hKMResource; void *pPrivateDriverData; UINT PrivateDriverDataSize; };
struct D3DDDI_ALLOCATIONINFO { D3DKMT_HANDLE hAllocation; void *pPrivateDriverData; UINT PrivateDriverDataSize, VidPnSourceId;
  union { struct { UINT Primary : 1; }; UINT Value; } Flags; };
struct D3DDDICB_ALLOCATE { void *pPrivateDriverData; UINT PrivateDriverDataSize; HANDLE hResource; D3DKMT_HANDLE hKMResource;
  UINT NumAllocations; D3DDDI_ALLOCATIONINFO *pAllocationInfo; };
extern "C" {
#include "render_allocation.h"
}
#include "direct_flip_contract.h"
#include "umd_primary_backbuffer.h"
#include "umd_planar_share.h"
#include "agx_video_math.h"
struct ADMISSION_UMD_RETIREMENT { HANDLE RuntimeResource; D3DKMT_HANDLE KernelResource, KernelAllocation; UINT Origin;
  BOOL Primary, Shared, DeviceAssociated; };
struct D3DDDI_DEVICECALLBACKS { HRESULT (*pfnAllocateCb)(HANDLE, D3DDDICB_ALLOCATE *); };
struct ADMISSION_UMD_DEVICE { ULONG Magic; D3D10DDI_HRTDEVICE RuntimeDevice; D3D10DDI_HRTCORELAYER RuntimeCoreLayer;
  const D3DDDI_DEVICECALLBACKS *KernelCallbacks; void (*SetErrorCallback)(D3D10DDI_HRTCORELAYER, HRESULT);
  HRESULT LastScreenError; };
struct ADMISSION_UMD_RESOURCE { ULONG Magic; D3D10DDI_HRTRESOURCE RuntimeResource; D3DKMT_HANDLE KernelAllocation;
  ADMISSION_UMD_DIRECT_FLIP_RESOURCE DirectFlip; ADMISSION_UMD_RETIREMENT *Retirement; BOOL WrittenPrimary; UINT DxgiFormat; };
#define ADMISSION_UMD_RESOURCE_MAGIC 0x52u
struct pipe_transfer; struct pipe_resource { int references; unsigned width0, height0; };
enum { AgxD3d10DeviceReady = 1 };
struct AGX_D3D10_WINDOWS_DEVICE { int Stage; ADMISSION_UMD_DEVICE Runtime; };
struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE { AGX_D3D10_WINDOWS_DEVICE *Device; ADMISSION_UMD_RESOURCE Resource; };
struct AgxPlanar;
struct Resource { void *owner_device; ULONGLONG owner_cookie; ULONG device_generation;
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *presentation; AgxPlanar *agx_planar; UINT usage, bind_flags, cpu_access;
  UINT MipLevels, NumSubResources; DXGI_FORMAT Format; pipe_resource *resource; pipe_transfer **transfers; };
struct AgxPlanarMap { uint8_t *client; };
struct AgxPlanar { Resource outer; Resource plane[2]; agx_video_planes layout; AgxPlanarMap *maps; };
struct Device { AGX_D3D10_WINDOWS_DEVICE *windows; D3D10DDI_HRTCORELAYER hRTCoreLayer;
  struct { void (*pfnSetErrorCb)(D3D10DDI_HRTCORELAYER, HRESULT); } UMCallbacks; };
static Device *CastDevice(D3D10DDI_HDEVICE h) { return (Device *)h.pDrvPrivate; }
static ADMISSION_UMD_DEVICE *AdmissionUmdDeviceFromHandle(D3D10DDI_HDEVICE h) { return (ADMISSION_UMD_DEVICE *)h.pDrvPrivate; }

/* the runtime: every code but these two removes the device */
static std::vector<HRESULT> reported; static bool removed;
static void runtime_set_error(D3D10DDI_HRTCORELAYER layer, HRESULT hr) {
  assert(layer.handle); reported.push_back(hr); if (hr != E_OUTOFMEMORY && hr != REMOVED) removed = true; }
static std::vector<std::pair<std::string, HRESULT>> receipts;
static void AdmissionUmdDiagnostic(PCSTR stage, HRESULT hr, const UINT *, UINT) { receipts.push_back({stage, hr}); }
static void AgxD3d10WindowsDiagnostic(const char *stage, HRESULT hr, const UINT *, UINT) { receipts.push_back({stage, hr}); }
static void AgxD3d10WindowsDiagnosticSetError(const char *, UINT, HRESULT) {}
static BOOL AgxD3d10WindowsDiagnosticSwitch(const char *) { return FALSE; }
static void AgxD3d11Receipt(volatile LONG *, const char *, const UINT *, UINT) {}
static bool AgxD3d11PlanarEnabled() { return true; }
static bool planar_sharing() { return true; }
static bool planar_targets() { return true; }
static BOOL AgxD3d10WindowsIdentity(void *, ULONGLONG *c, ULONG *g) { *c = *g = 1; return TRUE; }

static HRESULT kernel; static int allocations;
static HRESULT allocate_cb(HANDLE, D3DDDICB_ALLOCATE *a) {
  if (FAILED(kernel)) return kernel; ++allocations; a->pAllocationInfo->hAllocation = 7; return S_OK; }
static APPLE_AGX_U64 class_bytes = 1ull << 30;
static APPLE_AGX_U64 AdmissionUmdPresentationClassMaximumBytes(const ADMISSION_UMD_DEVICE *) { return class_bytes; }
static void AdmissionUmdDeviceIds(const ADMISSION_UMD_DEVICE *, UINT *) {}
static int AdmissionUmdRgbaPrimaryEnabled() { return 1; }
static ADMISSION_UMD_RETIREMENT *AdmissionUmdRetirementCreate() { return new ADMISSION_UMD_RETIREMENT(); }
static void AdmissionUmdRetirementFree(ADMISSION_UMD_RETIREMENT *r) { delete r; }
static void AdmissionUmdDestroyResource(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE r) {
  delete ((ADMISSION_UMD_RESOURCE *)r.pDrvPrivate)->Retirement; }
static pipe_resource planes[2];
static HRESULT import_result;
static HRESULT attach_presentation_planes(AGX_D3D10_WINDOWS_DEVICE *, AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *) { return import_result; }
static HRESULT attach_presentation_render_resource(AGX_D3D10_WINDOWS_DEVICE *, AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *, BOOL) { return import_result; }
static pipe_resource *AgxD3d10WindowsPlanarPlane(AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *p, UINT i) { return p ? &planes[i] : nullptr; }
static HRESULT AgxD3d10WindowsPresentationDestroy(void *, AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **p) {
  delete (*p)->Resource.Retirement; free(*p); *p = nullptr; return S_OK; }
static void pipe_resource_reference(pipe_resource **p, pipe_resource *r) { *p = r; }
static void APIENTRY UpdateSubresourcePlanar(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, const D3D10_DDI_BOX *, const VOID *, UINT, UINT) {}
static void inner_open(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *, D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE);
static struct { void (*pfnCreateResource)(D3D10DDI_HDEVICE, const D3D11DDIARG_CREATERESOURCE *, D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE);
  void (*pfnOpenResource)(D3D10DDI_HDEVICE, const D3D10DDIARG_OPENRESOURCE *, D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE);
  void (*pfnDestroyResource)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE); } inner = {nullptr, inner_open,
  [](D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE h) { free(((Resource *)h.pDrvPrivate)->transfers); }};
'''

CASES = r'''
/* the presentation part of the frontend's OpenResource, by that name */
namespace frontend { static void OpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *a, D3D10DDI_HRTRESOURCE rt) {
  AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *made = nullptr;
  const HRESULT hr = AgxD3d10WindowsPresentationOpen(CastDevice(hDevice)->windows, a, rt, &made);
  if (FAILED(hr)) { SetError(hDevice, hr); return; }
  AgxD3d10WindowsPresentationDestroy(nullptr, &made); } }
static void inner_open(D3D10DDI_HDEVICE d, const D3D10DDIARG_OPENRESOURCE *a, D3D10DDI_HRESOURCE, D3D10DDI_HRTRESOURCE rt) {
  frontend::OpenResource(d, a, rt); }

int main() {
  const D3DDDI_DEVICECALLBACKS callbacks = {allocate_cb};
  int token; AGX_D3D10_WINDOWS_DEVICE windows = {AgxD3d10DeviceReady,
      {1u, {&token}, {&token}, &callbacks, runtime_set_error, S_OK}};
  Device device = {&windows, {&token}, {runtime_set_error}};
  const D3D10DDI_HDEVICE h = {&device}, below = {&windows.Runtime}; const D3D10DDI_HRTRESOURCE rt = {&token};
  AgxPlanar storage; const D3D10DDI_HRESOURCE r = {&storage};
  auto begin = [&] { reported.clear(); receipts.clear(); removed = false; memset(&storage, 0xcc, sizeof(storage)); };
  /* refused: an error is reported, the device lives, the receipt has the first code */
  auto refused = [&](const char *stage, HRESULT first) { bool seen = false;
    for (auto &receipt : receipts) seen |= receipt.first == stage && receipt.second == first;
    return !reported.empty() && !removed && seen; };
  auto created = [&](unsigned format, UINT w, UINT hgt) { begin();
    D3D10DDI_MIPINFO mip = {w, hgt, 1, w, hgt, 1}; D3D11DDIARG_CREATERESOURCE c = {};
    c.pMipInfoList = &mip; c.ResourceDimension = 3; c.BindFlags = 8; c.MiscFlags = 2; c.Format = (DXGI_FORMAT)format;
    c.SampleDesc.Count = c.MipLevels = c.ArraySize = 1;
    planes[0] = {1, w, hgt}; planes[1] = {1, w / 2, hgt / 2};
    if (format >= 103) { CreateResourcePlanar(h, &c, r, rt); if (storage.outer.agx_planar) { planar_release(h, &storage); return true; } }
    else { ADMISSION_UMD_RESOURCE made = {}; AdmissionUmdCreateResourceWithMetadata(below, &c, {&made}, rt, 0u, 0u);
      delete made.Retirement; return made.Magic != 0u; }
    return false; };

  for (unsigned format : {103u, 104u, 105u}) {
    assert(created(format, 8192, 8192) && reported.empty());
    const int before = allocations;
    /* above 8192: refused before the presentation layer is asked */
    assert(!created(format, 8194, 16) && refused("reject-d3d11-planar", E_NOTIMPL) && reported.size() == 1);
    assert(!created(format, 16, 16384) && refused("reject-d3d11-planar", E_NOTIMPL) && reported.size() == 1);
    class_bytes = 1u << 20; /* more than the kernel's class holds */
    assert(!created(format, 2048, 2048) && refused("reject-d3d11-planar", E_NOTIMPL) && reported.size() == 1);
    class_bytes = 1ull << 30; assert(allocations == before);
  }
  for (unsigned format : {87u, 28u}) {
    assert(created(format, 8192, 16) && reported.empty());
    assert(!created(format, 8193, 16) && refused("runtime-set-error", E_INVALIDARG));
    class_bytes = 1u << 20; assert(!created(format, 2048, 2048) && refused("runtime-set-error", E_INVALIDARG)); class_bytes = 1ull << 30;
  }
  for (unsigned format : {103u, 87u}) { /* the kernel driver refuses the allocation (3119 the pool flag) */
    for (HRESULT hr : {E_INVALIDARG, E_FAIL, E_NOTIMPL, E_OUTOFMEMORY}) {
      kernel = hr; assert(!created(format, 64, 64) && refused("runtime-set-error", hr)); }
    /* a lost device stays lost */
    kernel = REMOVED; assert(!created(format, 64, 64) && reported[0] == REMOVED); kernel = S_OK;
  }

  for (unsigned format : {103u, 87u}) {
    ADMISSION_ALLOCATION_DESCRIPTION good;
    if (format == 103u) assert(AdmissionUmdPlanarDescribe(format, 64, 64, &good));
    else assert(AdmissionAllocationDescribe(64, 64, 4, 1, 21, 0, &good));
    const ADMISSION_PRESENT_RESOURCE_DATA named = {ADMISSION_PRESENT_RESOURCE_MAGIC, ADMISSION_PRESENT_RESOURCE_VERSION,
        sizeof(named), 0u, format, 0u, 0u};
    planes[0] = {1, 64, 64}; planes[1] = {1, 32, 32};
    auto opened = [&](auto change) { begin(); auto d = good; auto data = named;
      D3DDDI_OPENALLOCATIONINFO info = {9, &d, sizeof(d)};
      D3D10DDIARG_OPENRESOURCE a = {1, &info, {5}, &data, sizeof(data)};
      change(d, data, info, a);
      OpenResourcePlanar(h, &a, r, rt);
      if (format == 103u && reported.empty()) planar_release(h, &storage); };
    opened([](auto &, auto &, auto &, auto &) {}); assert(reported.empty());
    /* foreign descriptions and a foreign resource */
    opened([](auto &d, auto &, auto &, auto &) { d.Pitch += 64; }); assert(refused("runtime-set-error", E_INVALIDARG));
    opened([](auto &d, auto &, auto &, auto &) { d.Magic ^= 1; }); assert(refused("runtime-set-error", E_INVALIDARG));
    opened([](auto &d, auto &, auto &, auto &) { d.Width = 8194; }); assert(refused("runtime-set-error", E_INVALIDARG));
    opened([](auto &, auto &, auto &i, auto &) { i.PrivateDriverDataSize = 4; }); assert(refused("runtime-set-error", E_INVALIDARG));
    opened([](auto &, auto &data, auto &, auto &) { data.Magic ^= 1; }); assert(refused("runtime-set-error", E_INVALIDARG));
    opened([](auto &, auto &, auto &, auto &a) { a.NumAllocations = 2; }); assert(refused("runtime-set-error", E_INVALIDARG));
    /* a failed import is the frontend's report alone */
    import_result = E_FAIL; opened([](auto &, auto &, auto &, auto &) {});
    assert(refused("presentation-import", E_FAIL) && reported.size() == 1); import_result = S_OK;
  }
  /* any other call keeps its code: the runtime must hear of a broken device */
  begin(); AdmissionUmdSetError(&windows.Runtime, E_FAIL); assert(reported[0] == E_FAIL && removed);
}
'''


class SharedRefusalKeepsDevice(unittest.TestCase):
    def test_every_code_the_runtime_gets_leaves_the_device(self):
        umd = (KMD / 'umd/src/umd.c').read_text()
        runtime = (KMD / 'umd/src/umd_runtime_device.c').read_text()
        windows = (AGX / 'mesa/winsys/agx_d3d10_windows.cpp').read_text()
        planar = (AGX / 'mesa/d3d11/agx_d3d11_planar.cpp').read_text()
        script = (AGX / 'mesa/scripts/build-native-asahi-state.py').read_text()
        body = ''.join(block(runtime, 'VOID %s(' % name) for name in ('AdmissionUmdSetError', 'AdmissionUmdSetCreateError'))
        # definitions, not the prototypes at the top of umd.c
        body += ''.join(re.search(r'^%s[^;{]*\) \{.*?^}\n' % re.escape(sig), umd, re.S | re.M).group() for sig in (
            'static BOOLEAN AdmissionUmdSharedFormatStorage(', 'static BOOLEAN AdmissionUmdDescribePrimary(',
            'static BOOLEAN AdmissionUmdDescribePlanar(', 'static BOOLEAN AdmissionUmdDescribeShared(',
            'static BOOLEAN AdmissionUmdOpenedStorage(', 'static UINT AdmissionUmdPresentationSegment(',
            'VOID AdmissionUmdCreateResourceWithMetadata(', 'VOID APIENTRY AdmissionUmdOpenResource('))
        body += ''.join(block(windows, sig) for sig in (
            'BOOL AgxD3d10WindowsPlanarFormat(', 'BOOL AgxD3d10WindowsPlanarShareable(',
            'DXGI_FORMAT AgxD3d10WindowsPlanarOpened(', 'static HRESULT presentation_open(',
            'HRESULT AgxD3d10WindowsPresentationOpen(', 'HRESULT AgxD3d10WindowsPlanarOpen(',
            'HRESULT AgxD3d10WindowsPlanarCreate('))
        body += block(script, 'static inline HRESULT\nAgxCreateRefusal(')
        body += block(script, 'static inline void\nAgxSetErrorWithOrigin(')
        body += '#define SetError(device, hr) AgxSetErrorWithOrigin((device), (hr), __func__, __LINE__)\n'
        body += ''.join('static ' + block(planar, sig) for sig in (
            'void\nrefuse_from(', 'UINT\nplanar_component(', 'D3D10DDI_HRESOURCE\nplane_handle(',
            'bool\nplanar_supported(', 'void\nplanar_release('))
        body += re.search(r'^const DXGI_FORMAT plane_formats.*?;\n', planar, re.S | re.M).group()
        body += ''.join('static ' + block(planar, sig) for sig in (
            'bool\nplanar_attach(', 'void\ncreate_shared_planar(', 'void APIENTRY\nCreateResourcePlanar(',
            'void APIENTRY\nOpenResourcePlanar('))
        with tempfile.TemporaryDirectory(prefix='shared-refusal-') as tmp:
            case, exe, obj = Path(tmp) / 'case.cpp', Path(tmp) / 'case', Path(tmp) / 'a.o'
            case.write_text(SHIM + body + CASES)
            run(self, ['clang', '-std=c11', '-I', KMD / 'include', '-c', KMD / 'src/render_allocation.c', '-o', obj])
            run(self, ['clang++', '-std=c++17', '-g', '-Wno-everything', '-fsanitize=address,undefined',
                       '-I', KMD / 'include', '-I', KMD / 'umd/include', '-I', AGX / 'mesa/d3d11', case, obj, '-o', exe])
            run(self, [exe])


if __name__ == '__main__':
    unittest.main()
