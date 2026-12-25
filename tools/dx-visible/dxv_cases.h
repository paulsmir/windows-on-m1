/* dx-visible: the cases. Pure C, shared by the runner, the child and the host test. */
#ifndef DXV_CASES_H
#define DXV_CASES_H

typedef enum { DXV_D3D8, DXV_D3D9, DXV_D3D9EX, DXV_D3D10, DXV_D3D11, DXV_D3D12, DXV_GL, DXV_GDI } dxv_api;
/* COPY is D3DSWAPEFFECT_COPY for D3D9 and DXGI_SWAP_EFFECT_SEQUENTIAL for DXGI. */
typedef enum { DXV_BLT_DISCARD, DXV_BLT_COPY, DXV_FLIP_EX, DXV_FLIP_DISCARD, DXV_FLIP_SEQUENTIAL, DXV_SWAPBUFFERS, DXV_NO_PRESENT } dxv_present;
typedef enum { DXV_WINDOWED, DXV_BORDERLESS, DXV_EXCLUSIVE } dxv_screen;
/* RGB10A2 is R10G10B10A2_UNORM; RGBA16F holds linear values, RGBA8_SRGB is written through an encoding view */
typedef enum { DXV_X8R8G8B8, DXV_A8R8G8B8, DXV_X1R5G5B5, DXV_A1R5G5B5, DXV_R5G6B5, DXV_RGBA8, DXV_BGRA8, DXV_RGB10A2, DXV_RGBA16F, DXV_RGBA8_SRGB } dxv_format;

#define DXV_X86 1u
#define DXV_X64 2u
#define DXV_ARM64 4u
#define DXV_ALL 7u

#define DXV_SMALL_BACK 1u  /* the back buffer has 3/4 of the window's width and height: the present stretches */
#define DXV_OWN_RESOLVE 2u /* D3D11: drawn into a 4x RGBA16F texture, resolved by a shader with Texture2DMS.Load */
#define DXV_SRGB_VIEW 4u   /* D3D11: a _SRGB render target view of the UNORM back buffer, DXGI's special exception */
#define DXV_COMPUTE 8u     /* D3D11: a compute shader writes the back buffer (DXGI_USAGE_UNORDERED_ACCESS) */
#define DXV_TOGGLE 16u     /* into exclusive full screen after 3 presents, back into the window after 6 */
#define DXV_RESIZE 32u     /* back buffers of 3/4 the size after 3 presents (ResizeBuffers, Reset), of the full size after 6 */
#define DXV_NO_VSYNC 64u   /* interval 0; in the flip model with tearing allowed */
#define DXV_ALT_TAB 128u   /* as DXV_TOGGLE, and in full screen the focus goes to another window */
#define DXV_ALT_ENTER 256u /* DXGI: as DXV_TOGGLE, by the keys, which DXGI handles itself */
#define DXV_OLD_CREATE 512u /* CreateDeviceAndSwapChain, Direct3D 12: CreateSwapChain */
#define DXV_ANY_MODE 1024u /* the size is no display mode: Windows chooses one */
#define DXV_LOCKABLE 2048u /* D3D9: the picture is written through LockRect of the back buffer */
#define DXV_RECTS 4096u    /* D3D9: source and destination rectangle; DXGI: Present1 with a dirty rectangle */
#define DXV_OTHER_WINDOW 8192u /* D3D9: device of a hidden window, hDestWindowOverride */
#define DXV_TWO_CHAINS 16384u  /* a second swap chain on a hidden window; D3D9: ours is the additional one */
#define DXV_WAITABLE 32768u    /* frame latency waitable object */
#define DXV_COMPOSITION 65536u /* CreateSwapChainForComposition, shown by DirectComposition */
#define DXV_GETDC 131072u      /* the picture is painted by GDI into the back buffer (IDXGISurface1::GetDC) */
#define DXV_ON12 262144u       /* drawn by Direct3D 11 on 12 into the buffers of a Direct3D 12 swap chain */
#define DXV_DEFERRED 524288u   /* D3D11: recorded in a deferred context */
#define DXV_COMPUTE_ONLY 1048576u /* as DXV_COMPUTE, without a render target binding */
#define DXV_RENDER 2097152u    /* no window: a test picture compared with the software renderer */
#define DXV_LAST_SPECIAL DXV_RENDER

typedef struct {
    const char *name;
    dxv_api api;
    dxv_present present;
    dxv_screen screen;
    dxv_format format;
    unsigned samples;
    unsigned alpha;       /* alpha written by the clear and the geometry: 255 or 0 */
    unsigned archs;       /* full matrix */
    unsigned smoke_archs; /* smoke subset */
    unsigned extra;       /* 1: legality on this system not established; only in the set "extra" */
    unsigned special;     /* one of the above, else 0 */
    unsigned size;        /* width << 16 | height of the full-screen picture; 0: the desktop's */
    unsigned level;       /* D3D_FEATURE_LEVEL; 0: what the plain call gives */
    unsigned games;       /* set "games": the architectures; such a case is not in "full", which keeps its length */
} dxv_case;

extern const dxv_case dxv_cases[];
extern const unsigned dxv_case_count;

const dxv_case *dxv_find_case(const char *name);
/* 1 for the models which Windows shows only by composing a copy */
int dxv_is_blt(const dxv_case *c);
const char *dxv_arch_name(unsigned arch);
int dxv_is_set(const char *set);
/* set is "smoke", "games", "full" or "extra"; arch is one DXV_* bit */
int dxv_in_set(const dxv_case *c, const char *set, unsigned arch);
/* patterns: "a,b*": whole names, "*" stands for any characters. 1 = the name matches one of them */
int dxv_matches(const char *name, const char *patterns);
/* 1 if every pattern matches a case of the set on one of the archs: a mistyped exclusion must not run what it names */
int dxv_patterns_hit(const char *patterns, const char *set, unsigned archs);
#endif
