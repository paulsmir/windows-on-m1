/* dx-visible: the cases. Pure C, shared by the runner, the child and the host test. */
#ifndef DXV_CASES_H
#define DXV_CASES_H

typedef enum { DXV_D3D9, DXV_D3D9EX, DXV_D3D10, DXV_D3D11, DXV_D3D12, DXV_GL, DXV_GDI } dxv_api;
/* COPY is D3DSWAPEFFECT_COPY for D3D9 and DXGI_SWAP_EFFECT_SEQUENTIAL for DXGI. */
typedef enum { DXV_BLT_DISCARD, DXV_BLT_COPY, DXV_FLIP_EX, DXV_FLIP_DISCARD, DXV_FLIP_SEQUENTIAL, DXV_SWAPBUFFERS } dxv_present;
typedef enum { DXV_WINDOWED, DXV_BORDERLESS, DXV_EXCLUSIVE } dxv_screen;
/* RGB10A2 is R10G10B10A2_UNORM; RGBA16F holds linear values, RGBA8_SRGB is written through an encoding view */
typedef enum { DXV_X8R8G8B8, DXV_A8R8G8B8, DXV_R5G6B5, DXV_RGBA8, DXV_BGRA8, DXV_RGB10A2, DXV_RGBA16F, DXV_RGBA8_SRGB } dxv_format;

#define DXV_X86 1u
#define DXV_X64 2u
#define DXV_ARM64 4u
#define DXV_ALL 7u

#define DXV_SMALL_BACK 1u  /* the back buffer has 3/4 of the window's width and height: the present stretches */
#define DXV_OWN_RESOLVE 2u /* D3D11: drawn into a 4x RGBA16F texture, resolved by a shader with Texture2DMS.Load */
#define DXV_SRGB_VIEW 4u   /* D3D11: a _SRGB render target view of the UNORM back buffer, DXGI's special exception */
#define DXV_COMPUTE 8u     /* D3D11: a compute shader writes the back buffer (DXGI_USAGE_UNORDERED_ACCESS) */
#define DXV_TOGGLE 16u     /* DXGI: into exclusive full screen after 3 presents, back into the window after 6 */
#define DXV_RESIZE 32u     /* back buffers of 3/4 the size after 3 presents (ResizeBuffers, Reset), of the full size after 6 */
#define DXV_NO_VSYNC 64u   /* interval 0; in the flip model with tearing allowed */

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
} dxv_case;

extern const dxv_case dxv_cases[];
extern const unsigned dxv_case_count;

const dxv_case *dxv_find_case(const char *name);
/* 1 for the models which Windows shows only by composing a copy */
int dxv_is_blt(const dxv_case *c);
const char *dxv_arch_name(unsigned arch);
/* set is "smoke", "full" or "extra"; arch is one DXV_* bit */
int dxv_in_set(const dxv_case *c, const char *set, unsigned arch);
/* patterns: "a,b*": whole names, "*" stands for any characters. 1 = the name matches one of them */
int dxv_matches(const char *name, const char *patterns);
/* 1 if every pattern matches a case of the set on one of the archs: a mistyped exclusion must not run what it names */
int dxv_patterns_hit(const char *patterns, const char *set, unsigned archs);
#endif
