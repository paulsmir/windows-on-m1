#include "dxv_cases.h"
#include <string.h>

#define WIN DXV_WINDOWED
#define BL DXV_BORDERLESS
#define EX DXV_EXCLUSIVE
const dxv_case dxv_cases[] = {
    /* the control of the suite itself, in no set: the runner starts it before the first case */
    {"control-gdi-win", DXV_GDI, DXV_BLT_COPY, WIN, DXV_BGRA8, 1, 255, 0, 0, 0, 0},
    /* D3D9: DISCARD and COPY are blt; multisampling is legal with DISCARD only. "a0"
     * writes alpha 0 into the undefined X8 byte as real games do: it must stay opaque. */
    {"d3d9-discard-x8-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, DXV_ALL, 0, 0},
    {"d3d9-discard-x8-a0-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 0, DXV_ALL, 0, 0, 0},
    {"d3d9-discard-a8-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_A8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9-discard-x8-4x-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 4, 255, DXV_ALL, DXV_X86, 0, 0},
    {"d3d9-discard-x8-4x-small-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 4, 255, DXV_ALL, 0, 0, DXV_SMALL_BACK},
    {"d3d9-discard-a8-4x-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_A8R8G8B8, 4, 255, DXV_ALL, 0, 0, 0},
    {"d3d9-copy-x8-win", DXV_D3D9, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, DXV_X86, 0, 0},
    {"d3d9-copy-a8-win", DXV_D3D9, DXV_BLT_COPY, WIN, DXV_A8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9-discard-x8-borderless", DXV_D3D9, DXV_BLT_DISCARD, BL, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9-discard-x8-4x-borderless", DXV_D3D9, DXV_BLT_DISCARD, BL, DXV_X8R8G8B8, 4, 255, DXV_ALL, 0, 0, 0},
    {"d3d9-discard-x8-exclusive", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9-discard-x8-4x-exclusive", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 4, 255, DXV_ALL, 0, 0, 0},
    /* what old games ask for; whether Microsoft's layer offers 16 bits here is not established */
    {"d3d9-discard-r5g6b5-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_R5G6B5, 1, 255, DXV_ALL, 0, 1, 0},
    {"d3d9-discard-r5g6b5-exclusive", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_R5G6B5, 1, 255, DXV_ALL, 0, 1, 0},
    {"d3d9-discard-x8-resize-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE},
    {"d3d9-discard-x8-novsync-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, DXV_NO_VSYNC},
    /* D3D9Ex */
    {"d3d9ex-discard-x8-win", DXV_D3D9EX, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9ex-copy-x8-win", DXV_D3D9EX, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9ex-flipex-x8-win", DXV_D3D9EX, DXV_FLIP_EX, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, DXV_X86 | DXV_ARM64, 0, 0},
    {"d3d9ex-flipex-a8-win", DXV_D3D9EX, DXV_FLIP_EX, WIN, DXV_A8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9ex-flipex-x8-borderless", DXV_D3D9EX, DXV_FLIP_EX, BL, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9ex-flipex-x8-exclusive", DXV_D3D9EX, DXV_FLIP_EX, EX, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d9ex-discard-x8-exclusive", DXV_D3D9EX, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0},
    /* D3D10 */
    {"d3d10-discard-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_X86, 0, 0},
    {"d3d10-sequential-win", DXV_D3D10, DXV_BLT_COPY, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-discard-4x-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-discard-borderless", DXV_D3D10, DXV_BLT_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-discard-exclusive", DXV_D3D10, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-flipdiscard-win", DXV_D3D10, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 1, 0},
    {"d3d10-flipsequential-win", DXV_D3D10, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 1, 0},
    {"d3d10-discard-rgb10-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-discard-fp16-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-discard-srgb-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8_SRGB, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d10-discard-4x-exclusive", DXV_D3D10, DXV_BLT_DISCARD, EX, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0},
    /* D3D11 */
    {"d3d11-discard-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_ALL, 0, 0},
    {"d3d11-sequential-win", DXV_D3D11, DXV_BLT_COPY, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-4x-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-4x-small-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, DXV_SMALL_BACK},
    {"d3d11-discard-hdr4x-load-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_OWN_RESOLVE},
    {"d3d11-flipdiscard-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_ALL, 0, 0},
    {"d3d11-flipdiscard-a0-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 0, DXV_ALL, 0, 0, 0},
    {"d3d11-flipsequential-win", DXV_D3D11, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-bgra-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_BGRA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-borderless", DXV_D3D11, DXV_BLT_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-borderless", DXV_D3D11, DXV_FLIP_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-exclusive", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-exclusive", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    /* the other back buffer formats DXGI allows; sRGB ones in the blt model only */
    {"d3d11-discard-rgb10-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-rgb10-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-rgb10-borderless", DXV_D3D11, DXV_FLIP_DISCARD, BL, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-rgb10-exclusive", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-fp16-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-fp16-4x-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA16F, 4, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-fp16-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-fp16-borderless", DXV_D3D11, DXV_FLIP_DISCARD, BL, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-fp16-exclusive", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-discard-srgb-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8_SRGB, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d11-flipdiscard-srgbview-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_SRGB_VIEW},
    {"d3d11-discard-compute-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_COMPUTE},
    {"d3d11-flipdiscard-compute-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_COMPUTE},
    {"d3d11-discard-4x-exclusive", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0},
    /* what a player does: Alt+Enter and back, another resolution, vertical sync off */
    {"d3d11-discard-toggle-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_TOGGLE},
    {"d3d11-discard-4x-toggle-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, DXV_TOGGLE},
    {"d3d11-flipdiscard-toggle-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_TOGGLE},
    {"d3d11-discard-resize-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE},
    {"d3d11-flipdiscard-resize-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE},
    {"d3d11-flipdiscard-novsync-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_NO_VSYNC},
    /* D3D12: flip model only, by its contract */
    {"d3d12-flipdiscard-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_ALL, 0, 0},
    {"d3d12-flipsequential-win", DXV_D3D12, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-bgra-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_BGRA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-borderless", DXV_D3D12, DXV_FLIP_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-exclusive", DXV_D3D12, DXV_FLIP_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-rgb10-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-fp16-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-fp16-borderless", DXV_D3D12, DXV_FLIP_DISCARD, BL, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0},
    {"d3d12-flipdiscard-toggle-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_TOGGLE},
    {"d3d12-flipdiscard-resize-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE},
    {"d3d12-flipdiscard-novsync-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_NO_VSYNC},
    /* OpenGL: the package ships a 32-bit ICD only; 64-bit would measure Microsoft's software GL */
    {"gl-swapbuffers-win", DXV_GL, DXV_SWAPBUFFERS, WIN, DXV_RGBA8, 1, 255, DXV_X86, DXV_X86, 0, 0},
    {"gl-swapbuffers-borderless", DXV_GL, DXV_SWAPBUFFERS, BL, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, 0},
    {"gl-swapbuffers-64bit-win", DXV_GL, DXV_SWAPBUFFERS, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, 0},
};
const unsigned dxv_case_count = sizeof(dxv_cases) / sizeof(dxv_cases[0]);

const dxv_case *dxv_find_case(const char *name) {
    for (unsigned i = 0; i < dxv_case_count; ++i)
        if (!strcmp(dxv_cases[i].name, name)) return &dxv_cases[i];
    return 0;
}

int dxv_is_blt(const dxv_case *c) { return c->present == DXV_BLT_DISCARD || c->present == DXV_BLT_COPY; }

const char *dxv_arch_name(unsigned arch) { return arch == DXV_X86 ? "x86" : arch == DXV_X64 ? "x64" : "arm64"; }

int dxv_in_set(const dxv_case *c, const char *set, unsigned arch) {
    if (!strcmp(set, "smoke")) return (c->smoke_archs & arch) != 0;
    if (!strcmp(set, "extra")) return c->extra && (c->archs & arch) != 0;
    return !strcmp(set, "full") && !c->extra && (c->archs & arch) != 0;
}

static int match(const char *name, const char *p, const char *end) {
    if (p == end) return !*name;
    if (*p == '*') return match(name, p + 1, end) || (*name && match(name + 1, p, end));
    return *name == *p && match(name + 1, p + 1, end);
}

static const char *pattern_end(const char *p) {
    while (*p && *p != ',') ++p;
    return p;
}

int dxv_matches(const char *name, const char *patterns) {
    for (const char *p = patterns, *end;; p = end + 1) {
        end = pattern_end(p);
        if (p != end && match(name, p, end)) return 1;
        if (!*end) return 0;
    }
}

int dxv_patterns_hit(const char *patterns, const char *set, unsigned archs) {
    for (const char *p = patterns, *end;; p = end + 1) {
        int hit = 0;
        end = pattern_end(p);
        for (unsigned i = 0; p != end && i < dxv_case_count; ++i)
            for (unsigned arch = DXV_X86; arch <= DXV_ARM64; arch <<= 1)
                hit |= (archs & arch) && dxv_in_set(&dxv_cases[i], set, arch) && match(dxv_cases[i].name, p, end);
        if (!hit) return 0;
        if (!*end) return 1;
    }
}
