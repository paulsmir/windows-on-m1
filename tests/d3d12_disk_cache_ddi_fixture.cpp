// The shader-caching feature and the scope of one compile: the driver's own functions (/* DDI */) over a runtime table.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "agx_win32_disk_cache.h"
using UINT = unsigned; using UINT32 = uint32_t; using LONG = int; using SIZE_T = size_t; using HRESULT = int32_t; using BYTE = uint8_t;
using VOID = void;
#define APIENTRY
#define CALLBACK
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
#define ARRAYSIZE(a) (sizeof(a) / sizeof(*(a)))
#define SUCCEEDED(x) ((x) >= 0)
#define FAILED(x) ((x) < 0)
static constexpr HRESULT S_OK = 0, E_INVALIDARG = (HRESULT)0x80070057u, E_FAIL = (HRESULT)0x80004005u;
union LARGE_INTEGER { int64_t QuadPart; };
static void QueryPerformanceCounter(LARGE_INTEGER *v) { v->QuadPart = 0; }
static void QueryPerformanceFrequency(LARGE_INTEGER *v) { v->QuadPart = 1000000; }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedExchangeAdd(volatile LONG *p, LONG v) { LONG o = *p; *p = o + v; return o; }
static LONG InterlockedIncrement(volatile LONG *p) { *p = *p + 1; return *p; }
static const char *setting;
static unsigned GetEnvironmentVariableA(const char *n, char *o, size_t c) {
    assert(!strcmp(n, "APPLE_AGX_D3D12_DISK_CACHE"));
    if (!setting) return 0;
    if (strlen(setting) >= c) return (unsigned)strlen(setting) + 1;
    strcpy(o, setting);
    return (unsigned)strlen(setting);
}
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *, UINT) {}
struct D3D12DDI_HDEVICE { void *pDrvPrivate; };
struct D3D12DDI_HRTDEVICE { void *handle; };
struct D3D12DDI_HRTPIPELINESTATE { void *handle; };
/* WDK */
struct AGX_D3D12_OWNER {};
static bool identity = true;
static bool AgxD3d12OwnerDiskIdentity(AGX_D3D12_OWNER *owner) { return owner && identity; }
struct AgxD3d12Device {
    D3D12DDI_HRTDEVICE runtime;
    PFND3D12DDI_SHADERCACHEGETVALUE_CB_0021 disk_get;
    PFND3D12DDI_SHADERCACHESTOREVALUE_CB_0021 disk_store;
    void *owner;
};
struct AgxD3d12PipelineState { void *runtime; };
/* DDI */
static int reads, stores, rt_device, rt_pso;
static HRESULT APIENTRY Get(D3D12DDI_HRTDEVICE d, D3D12DDI_HRTPIPELINESTATE p, const D3D12DDI_SHADERCACHE_HASH *h, const void *k, SIZE_T n,
                            void *, SIZE_T *size) {
    assert(d.handle == &rt_device && p.handle == &rt_pso && h && k && n && !*size);
    ++reads;
    return E_FAIL;
}
static HRESULT APIENTRY Store(D3D12DDI_HRTDEVICE d, D3D12DDI_HRTPIPELINESTATE p, const D3D12DDI_SHADERCACHE_HASH *h, const void *k, SIZE_T n,
                              const void *v, SIZE_T size) {
    assert(d.handle == &rt_device && p.handle == &rt_pso && h && k && n && v && size);
    ++stores;
    return S_OK;
}
int main(int argc, char **argv) {
    setting = argc > 1 ? argv[1] : nullptr;
    const bool on = setting && !strcmp(setting, "1");
    AGX_D3D12_OWNER owner;
    AgxD3d12Device device = {{&rt_device}, nullptr, nullptr, &owner};
    AgxD3d12PipelineState pso = {&rt_pso}, internal = {nullptr};
    const D3D12DDI_HDEVICE handle = {&device};
    UINT32 n = 7, version = 0;
    D3D12DDI_FEATURE_0020 feature = {};
    assert(GetSupportedExtendedFeatures0020(handle, &n, nullptr) == S_OK && n == (on ? 1u : 0u));
    assert(GetSupportedExtendedFeatures0020(handle, nullptr, nullptr) == E_INVALIDARG);
    n = 1;
    assert(GetSupportedExtendedFeatures0020(handle, &n, &feature) == S_OK && n == (on ? 1u : 0u));
    assert(feature == (on ? D3D12DDI_FEATURE_0021_SHADERCACHING : D3D12DDI_FEATURE_0020{}));
    n = 0;
    assert(GetSupportedExtendedFeatures0020(handle, &n, &feature) == (on ? E_INVALIDARG : S_OK));
    n = 1;
    assert(GetSupportedExtendedFeatureVersions0020(handle, D3D12DDI_FEATURE_0021_SHADERCACHING, &n, &version) == (on ? S_OK : E_INVALIDARG));
    assert(version == (on ? D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0 : 0u) && n == (on ? 1u : 0u));
    assert(GetSupportedExtendedFeatureVersions0020(handle, D3D12DDI_FEATURE_0020_VIDEO, &n, &version) == E_INVALIDARG && !n);
    assert(EnableExtendedFeature0020(handle, D3D12DDI_FEATURE_0021_SHADERCACHING, 1u) == (on ? S_OK : E_INVALIDARG));
    assert(EnableExtendedFeature0020(handle, D3D12DDI_FEATURE_0021_SHADERCACHING, 2u) == E_INVALIDARG);
    assert(EnableExtendedFeature0020(handle, D3D12DDI_FEATURE_0043_RENDER_PASS, 1u) == E_INVALIDARG);

    agx_win32_disk_identity("test", 4);
    const auto use = [&](AgxD3d12PipelineState *p) {
        const int g = reads, s = stores;
        size_t size;
        {
            AgxD3d12DiskScope scope(&device, p);
            assert(!agx_win32_disk_get(AGX_WIN32_DISK_NATIVE, "k", 1, &size));
            agx_win32_disk_put(AGX_WIN32_DISK_NATIVE, "k", 1, "v", 1);
            assert(stores == s);
        }
        assert(reads - g == stores - s);
        return reads != g;
    };
    assert(!use(&pso)); // no callbacks yet
    D3D12DDI_SHADERCACHE_CALLBACKS_0021 table = {Get, nullptr};
    assert(SetExtendedFeatureCallbacks0021(handle, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, &table, sizeof(table)) == S_OK);
    assert(!use(&pso)); // half a table
    table.pfnShaderCacheStoreValueCb = Store;
    assert(SetExtendedFeatureCallbacks0021(handle, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, &table, sizeof(table) - 1) == (on ? E_INVALIDARG : S_OK));
    assert(SetExtendedFeatureCallbacks0021(handle, D3D12DDI_TABLE_TYPE{}, &table, sizeof(table)) == S_OK && !device.disk_get);
    assert(SetExtendedFeatureCallbacks0021(handle, D3D12DDI_TABLE_TYPE_0021_SHADERCACHE_CALLBACKS, &table, sizeof(table)) == S_OK);
    assert(use(&pso) == on && !use(&internal)); // a pipeline without a runtime handle stays out
    identity = false;
    assert(!use(&pso));
    std::puts("DISK_DDI_PASS");
}
