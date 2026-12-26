// The shader-caching feature and the scope of one compile: the driver's own functions (/* DDI */) over a runtime table.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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
static int64_t ticks, step;
static void QueryPerformanceCounter(LARGE_INTEGER *v) { v->QuadPart = ticks += step; }
static void QueryPerformanceFrequency(LARGE_INTEGER *v) { v->QuadPart = 1000000; }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedExchangeAdd(volatile LONG *p, LONG v) { LONG o = *p; *p = o + v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { LONG o = *p; if (o == c) *p = v; return o; }
static LONG InterlockedIncrement(volatile LONG *p) { *p = *p + 1; return *p; }
static const char *setting, *kinds;
static unsigned GetEnvironmentVariableA(const char *n, char *o, size_t c) {
    const bool which = !strcmp(n, "APPLE_AGX_D3D12_DISK_CACHE_KINDS");
    assert(which || !strcmp(n, "APPLE_AGX_D3D12_DISK_CACHE"));
    assert(!which || (!setting || strcmp(setting, "0"))); // the cache off: the kinds are not even read
    const char *s = which ? kinds : setting;
    if (!s) return 0;
    if (strlen(s) >= c) return (unsigned)strlen(s) + 1;
    strcpy(o, s);
    return (unsigned)strlen(s);
}
static UINT refused, last_get_error, row[4][12], rows;
static void AdmissionUmdDiagnostic(const char *n, HRESULT, const UINT *v, UINT count) {
    if (!strcmp(n, "measure-d3d12-disk-feature") && v[0] == 5u) refused = v[1];
    if (!strcmp(n, "measure-d3d12-disk-cache")) last_get_error = v[count - 3];
    if (!strcmp(n, "measure-d3d12-disk-kind")) {
        assert(count == 12 && v[0] >= 1 && v[0] <= 3);
        memcpy(row[v[0]], v, sizeof(row[0]));
        rows |= 1u << (v[0] - 1);
    }
}

/* The token of a process. The layouts are winnt.h's; a SID is its bytes. */
using DWORD = uint32_t; using BOOL = int; using HANDLE = void *; using PSID = void *;
enum TOKEN_INFORMATION_CLASS { TokenUser = 1, TokenGroups = 2, TokenElevation = 20, TokenIntegrityLevel = 25 };
struct TOKEN_ELEVATION { DWORD TokenIsElevated; };
struct SID_AND_ATTRIBUTES { PSID Sid; DWORD Attributes; };
struct TOKEN_MANDATORY_LABEL { SID_AND_ATTRIBUTES Label; };
struct TOKEN_USER { SID_AND_ATTRIBUTES User; };
struct TOKEN_GROUPS { DWORD GroupCount; SID_AND_ATTRIBUTES Groups[1]; };
struct SID_IDENTIFIER_AUTHORITY { BYTE Value[6]; };
struct Sid { BYTE revision, count; SID_IDENTIFIER_AUTHORITY authority; DWORD sub[8]; };
static constexpr DWORD TOKEN_QUERY = 8, HEAP_ZERO_MEMORY = 8, SECURITY_MANDATORY_MEDIUM_RID = 0x2000;
static SID_IDENTIFIER_AUTHORITY *GetSidIdentifierAuthority(PSID s) { return &static_cast<Sid *>(s)->authority; }
static BYTE *GetSidSubAuthorityCount(PSID s) { return &static_cast<Sid *>(s)->count; }
static DWORD *GetSidSubAuthority(PSID s, DWORD i) { assert(i < static_cast<Sid *>(s)->count); return &static_cast<Sid *>(s)->sub[i]; }
static const char *process = "";
static bool is(const char *n) { return !strcmp(process, n); }
static int open_tokens, blocks;
static HANDLE GetProcessHeap() { return &blocks; }
static void *HeapAlloc(HANDLE, DWORD, size_t n) { if (is("no-memory")) return nullptr; ++blocks; return calloc(1, n); }
static BOOL HeapFree(HANDLE, DWORD, void *p) { --blocks; free(p); return 1; }
static HANDLE GetCurrentProcess() { return &open_tokens; }
static DWORD GetCurrentProcessId() { return 7; }
static BOOL ProcessIdToSessionId(DWORD id, DWORD *session) { assert(id == 7); *session = is("session0") ? 0 : 1; return !is("no-session"); }
static BOOL OpenProcessToken(HANDLE p, DWORD access, HANDLE *token) {
    assert(p == &open_tokens && access == TOKEN_QUERY);
    if (is("no-token")) return 0;
    ++open_tokens;
    *token = &refused;
    return 1;
}
static BOOL CloseHandle(HANDLE h) { assert(h == &refused); --open_tokens; return 1; }
static BOOL GetTokenInformation(HANDLE token, TOKEN_INFORMATION_CLASS kind, void *data, DWORD size, DWORD *needed) {
    assert(token == &refused);
    if (kind == TokenElevation) {
        assert(size == sizeof(TOKEN_ELEVATION));
        static_cast<TOKEN_ELEVATION *>(data)->TokenIsElevated = is("elevated");
        return !is("no-elevation");
    }
    if (is(kind == TokenIntegrityLevel ? "no-level" : kind == TokenUser ? "no-user" : "no-groups")) return 0;
    static const Sid everyone = {1, 1, {{0, 0, 0, 0, 0, 1}}, {0}}, users = {1, 2, {{0, 0, 0, 0, 0, 5}}, {32, 545}},
                     empty = {1, 0, {{0, 0, 0, 0, 0, 5}}, {}};
    const auto nt = [](BYTE n, DWORD a, DWORD b = 0, DWORD c = 0) { return Sid{1, n, {{0, 0, 0, 0, 0, 5}}, {a, b, c, 1, 1001}}; };
    if (kind == TokenGroups) {
        struct Groups { TOKEN_GROUPS head; SID_AND_ATTRIBUTES more[3]; Sid sids[4]; };
        *needed = sizeof(Groups);
        if (size < sizeof(Groups)) return 0;
        auto *g = static_cast<Groups *>(data);
        g->sids[0] = everyone; g->sids[1] = empty; g->sids[2] = users;
        g->sids[3] = is("service") ? nt(1, 6) : is("service-sid") ? nt(5, 80, 1) : nt(1, 4);
        g->head.GroupCount = 4;
        for (int i = 0; i < 4; ++i) g->head.Groups[i].Sid = &g->sids[i];
        return 1;
    }
    struct One { SID_AND_ATTRIBUTES head; Sid sid; };
    static_assert(sizeof(TOKEN_USER) == sizeof(SID_AND_ATTRIBUTES) && sizeof(TOKEN_MANDATORY_LABEL) == sizeof(SID_AND_ATTRIBUTES));
    *needed = sizeof(One);
    if (size < sizeof(One)) return 0;
    auto *one = static_cast<One *>(data);
    one->head.Sid = &one->sid;
    if (kind == TokenIntegrityLevel)
        one->sid = Sid{1, 1, {{0, 0, 0, 0, 0, 16}}, {is("high") ? 0x3000u : is("medium-plus") ? 0x2100u : is("system-level") ? 0x4000u
                                                    : is("low") || is("app-container") ? 0x1000u : 0x2000u}};
    else
        one->sid = is("system") ? nt(1, 18) : is("local-service") ? nt(1, 19) : is("service-account") ? nt(5, 80, 1)
                 : is("dwm") ? nt(3, 90, 0, 1) : is("font-host") ? nt(3, 96, 0, 1)
                 : is("entra") ? Sid{1, 5, {{0, 0, 0, 0, 0, 12}}, {1, 2, 3, 4, 5}} : nt(5, 21, 1, 2);
    return 1;
}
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
static bool size_with_error;
static HRESULT APIENTRY Get(D3D12DDI_HRTDEVICE d, D3D12DDI_HRTPIPELINESTATE p, const D3D12DDI_SHADERCACHE_HASH *h, const void *k, SIZE_T n,
                            void *v, SIZE_T *size) {
    assert(d.handle == &rt_device && p.handle == &rt_pso && h && k && n && !v == !*size);
    if (!v) ++reads;
    if (size_with_error) *size = 5;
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
    if (argc > 2) process = argv[2];
    const UINT reason = argc > 3 ? (UINT)atoi(argv[3]) : 0u;
    kinds = argc > 4 ? argv[4] : nullptr;
    const UINT chosen = kinds ? (UINT)atoi(kinds) : 6u; // unset: no translations; with reason 7: anything
    const bool on = (!setting || strcmp(setting, "0")) && !reason; // on by default, exactly 0 turns it off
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
            for (UINT k = 1; k <= 3; ++k) {
                const int before = reads;
                assert(!agx_win32_disk_get((agx_win32_disk_kind)k, "k", 1, &size));
                agx_win32_disk_put((agx_win32_disk_kind)k, "k", 1, "v", 1);
                assert(reads == before || (reads == before + 1 && chosen >> (k - 1) & 1u));
            }
            assert(stores == s);
        }
        assert(reads - g == stores - s && (reads == g || reads - g == __builtin_popcount(chosen)));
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
    assert(refused == reason && !open_tokens && !blocks); // told once, with the reason
    if (on) { // the size question's error is not an error; the read's is
        const D3D12DDI_SHADERCACHE_HASH h = {};
        AgxD3d12DiskScope scope(&device, &pso);
        uint8_t hash[16], value[5];
        const auto ask = [&](void *out, size_t size) {
            disk_get_error = 0;
            disk_calls = 0;
            const int result = AgxD3d12DiskScope::Get(&scope, AGX_WIN32_DISK_NATIVE, hash, "k", 1, out, &size);
            assert(last_get_error == (UINT)disk_get_error);
            return result;
        };
        memcpy(hash, &h, sizeof(hash));
        assert(ask(nullptr, 0) && last_get_error == (UINT)E_FAIL);
        size_with_error = true;
        assert(ask(nullptr, 0) && !last_get_error);
        assert(ask(value, sizeof(value)) && last_get_error == (UINT)E_FAIL);
        size_with_error = false;
        // the receipt by kind: each time under its own kind, gets apart from stores, the longest get
        const UINT get_us = row[3][6], store_us = row[3][11];
        rows = 0;
        const int took[] = {3, 50, 4};
        for (const int us : took) {
            step = us;
            ask(nullptr, 0);
        }
        disk_calls = 0;
        step = 7;
        assert(!AgxD3d12DiskScope::Store(&scope, AGX_WIN32_DISK_PASSES, hash, "k", 1, value, 1));
        assert(rows == chosen);
        if (chosen & 4u) assert(row[3][1] == chosen && row[3][6] == get_us + 57 && row[3][7] == 50 && row[3][11] == store_us);
        if (chosen & 4u) assert(row[3][2] == 1 && !row[3][3] && !row[3][4] && row[3][8] == 1 && !row[3][9] && row[3][10] > 1);
        if (chosen & 2u) assert(!row[2][6] && !row[2][7] && row[2][11] == 7);
        if (chosen & 1u) assert(!row[1][6] && !row[1][11] && row[1][8] == 1);
    }
    identity = false;
    assert(!use(&pso));
    std::puts("DISK_DDI_PASS");
}
