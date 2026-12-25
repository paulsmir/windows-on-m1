#include "dxv_cases.h"
#include <string.h>

#define WIN DXV_WINDOWED
#define BL DXV_BORDERLESS
#define EX DXV_EXCLUSIVE
#define SIZE(w, h) ((w) << 16 | (h))
const dxv_case dxv_cases[] = {
    /* the control of the suite itself, in no set: the runner starts it before the first case */
    {"control-gdi-win", DXV_GDI, DXV_BLT_COPY, WIN, DXV_BGRA8, 1, 255, 0, 0, 0, 0, 0, 0, 0},
    /* D3D9: DISCARD and COPY are blt; multisampling is legal with DISCARD only. "a0"
     * writes alpha 0 into the undefined X8 byte as real games do: it must stay opaque. */
    {"d3d9-discard-x8-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, DXV_ALL, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-a0-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 0, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-discard-a8-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_A8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-4x-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 4, 255, DXV_ALL, DXV_X86, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-4x-small-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 4, 255, DXV_ALL, 0, 0, DXV_SMALL_BACK, 0, 0, 0},
    {"d3d9-discard-a8-4x-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_A8R8G8B8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-copy-x8-win", DXV_D3D9, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, DXV_X86, 0, 0, 0, 0, 0},
    {"d3d9-copy-a8-win", DXV_D3D9, DXV_BLT_COPY, WIN, DXV_A8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-borderless", DXV_D3D9, DXV_BLT_DISCARD, BL, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-4x-borderless", DXV_D3D9, DXV_BLT_DISCARD, BL, DXV_X8R8G8B8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-exclusive", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9-discard-x8-4x-exclusive", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    /* what old games ask for; whether Microsoft's layer offers 16 bits here is not established */
    {"d3d9-discard-r5g6b5-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_R5G6B5, 1, 255, DXV_ALL, 0, 1, 0, 0, 0, 0},
    {"d3d9-discard-r5g6b5-exclusive", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_R5G6B5, 1, 255, DXV_ALL, 0, 1, 0, 0, 0, 0},
    {"d3d9-discard-x8-resize-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE, 0, 0, 0},
    {"d3d9-discard-x8-novsync-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, DXV_NO_VSYNC, 0, 0, 0},
    /* D3D9Ex */
    {"d3d9ex-discard-x8-win", DXV_D3D9EX, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9ex-copy-x8-win", DXV_D3D9EX, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9ex-flipex-x8-win", DXV_D3D9EX, DXV_FLIP_EX, WIN, DXV_X8R8G8B8, 1, 255, DXV_ALL, DXV_X86 | DXV_ARM64, 0, 0, 0, 0, 0},
    {"d3d9ex-flipex-a8-win", DXV_D3D9EX, DXV_FLIP_EX, WIN, DXV_A8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9ex-flipex-x8-borderless", DXV_D3D9EX, DXV_FLIP_EX, BL, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9ex-flipex-x8-exclusive", DXV_D3D9EX, DXV_FLIP_EX, EX, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d9ex-discard-x8-exclusive", DXV_D3D9EX, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    /* D3D10 */
    {"d3d10-discard-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_X86, 0, 0, 0, 0, 0},
    {"d3d10-sequential-win", DXV_D3D10, DXV_BLT_COPY, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-discard-4x-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-discard-borderless", DXV_D3D10, DXV_BLT_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-discard-exclusive", DXV_D3D10, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-flipdiscard-win", DXV_D3D10, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 1, 0, 0, 0, 0},
    {"d3d10-flipsequential-win", DXV_D3D10, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 1, 0, 0, 0, 0},
    {"d3d10-discard-rgb10-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-discard-fp16-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-discard-srgb-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8_SRGB, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d10-discard-4x-exclusive", DXV_D3D10, DXV_BLT_DISCARD, EX, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    /* D3D11 */
    {"d3d11-discard-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_ALL, 0, 0, 0, 0, 0},
    {"d3d11-sequential-win", DXV_D3D11, DXV_BLT_COPY, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-4x-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-4x-small-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, DXV_SMALL_BACK, 0, 0, 0},
    {"d3d11-discard-hdr4x-load-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_OWN_RESOLVE, 0, 0, 0},
    {"d3d11-flipdiscard-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_ALL, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-a0-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 0, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipsequential-win", DXV_D3D11, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-bgra-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_BGRA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-borderless", DXV_D3D11, DXV_BLT_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-borderless", DXV_D3D11, DXV_FLIP_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-exclusive", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-exclusive", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    /* the other back buffer formats DXGI allows; sRGB ones in the blt model only */
    {"d3d11-discard-rgb10-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-rgb10-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-rgb10-borderless", DXV_D3D11, DXV_FLIP_DISCARD, BL, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-rgb10-exclusive", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-fp16-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-fp16-4x-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA16F, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-fp16-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-fp16-borderless", DXV_D3D11, DXV_FLIP_DISCARD, BL, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-fp16-exclusive", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-discard-srgb-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8_SRGB, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d11-flipdiscard-srgbview-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_SRGB_VIEW, 0, 0, 0},
    {"d3d11-discard-compute-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_COMPUTE, 0, 0, 0},
    {"d3d11-flipdiscard-compute-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_COMPUTE, 0, 0, 0},
    {"d3d11-discard-4x-exclusive", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    /* what a player does: Alt+Enter and back, another resolution, vertical sync off */
    {"d3d11-discard-toggle-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_TOGGLE, 0, 0, 0},
    {"d3d11-discard-4x-toggle-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 4, 255, DXV_ALL, 0, 0, DXV_TOGGLE, 0, 0, 0},
    {"d3d11-flipdiscard-toggle-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_TOGGLE, 0, 0, 0},
    {"d3d11-discard-resize-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE, 0, 0, 0},
    {"d3d11-flipdiscard-resize-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE, 0, 0, 0},
    {"d3d11-flipdiscard-novsync-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_NO_VSYNC, 0, 0, 0},
    /* D3D12: flip model only, by its contract */
    {"d3d12-flipdiscard-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, DXV_ALL, 0, 0, 0, 0, 0},
    {"d3d12-flipsequential-win", DXV_D3D12, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-bgra-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_BGRA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-borderless", DXV_D3D12, DXV_FLIP_DISCARD, BL, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-exclusive", DXV_D3D12, DXV_FLIP_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-rgb10-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-fp16-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-fp16-borderless", DXV_D3D12, DXV_FLIP_DISCARD, BL, DXV_RGBA16F, 1, 255, DXV_ALL, 0, 0, 0, 0, 0, 0},
    {"d3d12-flipdiscard-toggle-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_TOGGLE, 0, 0, 0},
    {"d3d12-flipdiscard-resize-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_RESIZE, 0, 0, 0},
    {"d3d12-flipdiscard-novsync-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_ALL, 0, 0, DXV_NO_VSYNC, 0, 0, 0},
    /* OpenGL: the package ships a 32-bit ICD only; 64-bit would measure Microsoft's software GL */
    {"gl-swapbuffers-win", DXV_GL, DXV_SWAPBUFFERS, WIN, DXV_RGBA8, 1, 255, DXV_X86, DXV_X86, 0, 0, 0, 0, 0},
    {"gl-swapbuffers-borderless", DXV_GL, DXV_SWAPBUFFERS, BL, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, 0, 0, 0, 0},
    {"gl-swapbuffers-64bit-win", DXV_GL, DXV_SWAPBUFFERS, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, 0, 0, 0, 0},
    /* ---- the set "games": what games of the last twenty-five years ask for ---- */
    /* full screen at a size of their own */
    {"d3d9-exclusive-640x480", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(640, 480), 0, DXV_X86},
    {"d3d9-exclusive-800x600", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(800, 600), 0, DXV_X86},
    {"d3d9-exclusive-1024x768", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(1024, 768), 0, DXV_X86},
    {"d3d9-exclusive-1280x720", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(1280, 720), 0, DXV_X86},
    {"d3d9-exclusive-1280x1024", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(1280, 1024), 0, DXV_X86},
    {"d3d9-exclusive-1920x1080", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(1920, 1080), 0, DXV_X86},
    {"d3d9-exclusive-4x-1280x720", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 4, 255, DXV_X86, 0, 0, 0, SIZE(1280, 720), 0, DXV_X86},
    {"d3d10-exclusive-1280x720", DXV_D3D10, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, 0, SIZE(1280, 720), 0, DXV_X86},
    {"d3d11-exclusive-1280x720", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, SIZE(1280, 720), 0, DXV_X64},
    {"d3d11-exclusive-1920x1080", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, SIZE(1920, 1080), 0, DXV_X64},
    {"d3d11-flip-exclusive-1920x1080", DXV_D3D11, DXV_FLIP_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, SIZE(1920, 1080), 0, DXV_X64},
    /* no display mode: DXGI takes the closest one and scales */
    {"d3d11-exclusive-1366x768", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ANY_MODE, SIZE(1366, 768), 0, DXV_X64},
    {"d3d12-exclusive-1920x1080", DXV_D3D12, DXV_FLIP_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, SIZE(1920, 1080), 0, DXV_X64},
    /* window to full screen and back, by Reset, by Alt+Enter, and with the focus lost in full screen (Alt+Tab);
     * they end in the window, so that a capture proves the picture */
    {"d3d9-toggle-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_TOGGLE, 0, 0, DXV_X86},
    {"d3d9-toggle-1280x720-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_TOGGLE, SIZE(1280, 720), 0, DXV_X86},
    {"d3d9-alttab-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_ALT_TAB, 0, 0, DXV_X86},
    {"d3d9-alttab-1280x720-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_ALT_TAB, SIZE(1280, 720), 0, DXV_X86},
    {"d3d9ex-alttab-win", DXV_D3D9EX, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_ALT_TAB, 0, 0, DXV_X86},
    {"d3d11-alttab-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ALT_TAB, 0, 0, DXV_X64},
    {"d3d11-flip-alttab-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ALT_TAB, 0, 0, DXV_X64},
    {"d3d12-alttab-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ALT_TAB, 0, 0, DXV_X64},
    {"d3d11-altenter-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ALT_ENTER, 0, 0, DXV_X64},
    {"d3d11-flip-altenter-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ALT_ENTER, 0, 0, DXV_X64},
    /* the older ways to a device and a swap chain; feature levels */
    {"d3d10-oldcreate-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, DXV_OLD_CREATE, 0, 0, DXV_X86},
    {"d3d10-oldcreate-exclusive-1280x720", DXV_D3D10, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, DXV_OLD_CREATE, SIZE(1280, 720), 0, DXV_X86},
    {"d3d11-oldcreate-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_OLD_CREATE, 0, 0, DXV_X64},
    {"d3d11-oldcreate-exclusive-1280x720", DXV_D3D11, DXV_BLT_DISCARD, EX, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_OLD_CREATE, SIZE(1280, 720), 0, DXV_X64},
    {"d3d12-oldcreate-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_OLD_CREATE, 0, 0, DXV_X64},
    {"d3d10_1-discard-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, 0, 0, 0xA100, DXV_X86},
    {"d3d10_1-level10_0-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, 0, 0, 0xA000, DXV_X86},
    {"d3d11-level9_1-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, 0, 0x9100, DXV_X64},
    {"d3d11-level9_3-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, 0, 0x9300, DXV_X64},
    {"d3d11-level10_0-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, 0, 0xA000, DXV_X64},
    {"d3d11-level10_1-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, 0, 0, 0xA100, DXV_X64},
    /* two samples, 16 bits, a locked back buffer, partial and redirected presents, more than one chain */
    {"d3d9-discard-x8-2x-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 2, 255, DXV_X86, 0, 0, 0, 0, 0, DXV_X86},
    {"d3d10-discard-2x-win", DXV_D3D10, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 2, 255, DXV_X86, 0, 0, 0, 0, 0, DXV_X86},
    {"d3d11-discard-2x-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 2, 255, DXV_X64, 0, 0, 0, 0, 0, DXV_X64},
    {"d3d9-r5g6b5-games-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_R5G6B5, 1, 255, DXV_X86, 0, 0, 0, 0, 0, DXV_X86},
    /* "a0" writes alpha 0 into the undefined bit: it must stay opaque */
    {"d3d9-x1r5g5b5-games-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X1R5G5B5, 1, 255, DXV_X86, 0, 1, 0, 0, 0, DXV_X86},
    {"d3d9-x1r5g5b5-a0-games-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X1R5G5B5, 1, 0, DXV_X86, 0, 1, 0, 0, 0, DXV_X86},
    {"d3d9-a1r5g5b5-games-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_A1R5G5B5, 1, 255, DXV_X86, 0, 1, 0, 0, 0, DXV_X86},
    {"d3d9-exclusive-r5g6b5-800x600", DXV_D3D9, DXV_BLT_DISCARD, EX, DXV_R5G6B5, 1, 255, DXV_X86, 0, 1, 0, SIZE(800, 600), 0, DXV_X86},
    {"d3d9-lockable-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_LOCKABLE, 0, 0, DXV_X86},
    {"d3d9-rects-win", DXV_D3D9, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_RECTS, 0, 0, DXV_X86},
    {"d3d9-otherwindow-win", DXV_D3D9, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_OTHER_WINDOW, 0, 0, DXV_X86},
    {"d3d9-addchain-win", DXV_D3D9, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_TWO_CHAINS, 0, 0, DXV_X86},
    {"d3d11-twochains-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_TWO_CHAINS, 0, 0, DXV_X64},
    {"d3d11-flip-twochains-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_TWO_CHAINS, 0, 0, DXV_X64},
    {"d3d11-sequential-dirty-win", DXV_D3D11, DXV_BLT_COPY, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_RECTS, 0, 0, DXV_X64},
    {"d3d11-flipsequential-dirty-win", DXV_D3D11, DXV_FLIP_SEQUENTIAL, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_RECTS, 0, 0, DXV_X64},
    /* Direct3D 8: d3d8.dll exists for 32-bit programs only */
    {"d3d8-discard-win", DXV_D3D8, DXV_BLT_DISCARD, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, 0, 0, DXV_X86},
    {"d3d8-copy-win", DXV_D3D8, DXV_BLT_COPY, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, 0, 0, DXV_X86},
    {"d3d8-exclusive-640x480", DXV_D3D8, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(640, 480), 0, DXV_X86},
    {"d3d8-exclusive-1024x768", DXV_D3D8, DXV_BLT_DISCARD, EX, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, 0, SIZE(1024, 768), 0, DXV_X86},
    {"d3d8-exclusive-r5g6b5-800x600", DXV_D3D8, DXV_BLT_DISCARD, EX, DXV_R5G6B5, 1, 255, DXV_X86, 0, 1, 0, SIZE(800, 600), 0, DXV_X86},
    /* newer programs, launchers and browsers */
    {"d3d11-flip-waitable-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_WAITABLE, 0, 0, DXV_X64},
    {"d3d12-flip-waitable-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_WAITABLE, 0, 0, DXV_X64},
    {"d3d11-composition-win", DXV_D3D11, DXV_FLIP_SEQUENTIAL, WIN, DXV_BGRA8, 1, 255, DXV_X64, 0, 0, DXV_COMPOSITION, 0, 0, DXV_X64},
    {"d3d11-discard-getdc-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_BGRA8, 1, 255, DXV_X64, 0, 0, DXV_GETDC, 0, 0, DXV_X64},
    {"d3d11-flip-getdc-win", DXV_D3D11, DXV_FLIP_SEQUENTIAL, WIN, DXV_BGRA8, 1, 255, DXV_X64, 0, 0, DXV_GETDC, 0, 0, DXV_X64},
    {"d3d11on12-flip-win", DXV_D3D12, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_ON12, 0, 0, DXV_X64},
    {"d3d11-deferred-win", DXV_D3D11, DXV_BLT_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_DEFERRED, 0, 0, DXV_X64},
    {"d3d11-flip-deferred-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_DEFERRED, 0, 0, DXV_X64},
    /* back buffers which only a compute shader writes */
    {"d3d11-flip-rgb10-computeonly-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGB10A2, 1, 255, DXV_X64, 0, 0, DXV_COMPUTE_ONLY, 0, 0, DXV_X64},
    {"d3d11-flip-fp16-computeonly-win", DXV_D3D11, DXV_FLIP_DISCARD, WIN, DXV_RGBA16F, 1, 255, DXV_X64, 0, 0, DXV_COMPUTE_ONLY, 0, 0, DXV_X64},
    /* what is drawn, not how it is shown: tiles with depth, mip levels, blending, compressed textures and
     * so on, read back and compared with Microsoft's software renderer */
    {"render-d3d9", DXV_D3D9, DXV_NO_PRESENT, WIN, DXV_X8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_RENDER, 0, 0, DXV_X86},
    {"render-d3d10", DXV_D3D10, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X86, 0, 0, DXV_RENDER, 0, 0, DXV_X86},
    {"render-d3d11", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_RENDER, 0, 0, DXV_X64},
    {"render-d3d12", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 0, DXV_RENDER, 0, 0, DXV_X64},
    /* newer engines (dxv_next.c): binding tier 3, enhanced barriers; Shader Model 6.6: the heap in a kernel and in a drawing,
     * derivatives in a kernel, for groups of two dimensions and of one. In the set "extra" while drivers need not report them. */
    {"next-d3d12-tier3", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"next-d3d12-barriers", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"next-d3d12-heap", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"next-d3d12-draw", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"next-d3d12-quads", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"next-d3d12-row", DXV_D3D12, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64, 0, 1, DXV_RENDER, 0, 0, 0},
    /* video (dxv_video.c): NV12 and P010 textures, and the video processor, against the values of the standards */
    {"video-create", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-copy", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-views", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-target", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-shared", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-refuse", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-colour", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-wide", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-rects", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-streams", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-outputs", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-state", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-media", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    {"video-off", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_RGBA8, 1, 255, DXV_X64 | DXV_ARM64, 0, 1, DXV_RENDER, 0, 0, 0},
    /* one texture, two devices (dxv_share.c): a partial drawing, copy or write keeps what the other device drew */
    {"share-d3d11", DXV_D3D11, DXV_NO_PRESENT, WIN, DXV_BGRA8, 1, 255, DXV_X64, 0, 0, DXV_RENDER, 0, 0, DXV_X64},
    /* an in-game overlay over a Direct3D 9 game (dxv_overlay9.c): textures changed in parts, drawn with alpha */
    {"overlay-d3d9", DXV_D3D9, DXV_NO_PRESENT, WIN, DXV_A8R8G8B8, 1, 255, DXV_X86, 0, 0, DXV_RENDER, 0, 0, DXV_X86},
    /* the same over a 16:9 picture with black bars, in a back buffer with 4 samples and depth */
    {"overlay-d3d9-bars", DXV_D3D9, DXV_NO_PRESENT, WIN, DXV_A8R8G8B8, 4, 255, DXV_X86, 0, 0, DXV_RENDER, 0, 0, DXV_X86},
};
const unsigned dxv_case_count = sizeof(dxv_cases) / sizeof(dxv_cases[0]);

const dxv_case *dxv_find_case(const char *name) {
    for (unsigned i = 0; i < dxv_case_count; ++i)
        if (!strcmp(dxv_cases[i].name, name)) return &dxv_cases[i];
    return 0;
}

int dxv_is_blt(const dxv_case *c) { return c->present == DXV_BLT_DISCARD || c->present == DXV_BLT_COPY; }

int dxv_is_set(const char *set) {
    return !strcmp(set, "smoke") || !strcmp(set, "games") || !strcmp(set, "full") || !strcmp(set, "extra");
}

const char *dxv_arch_name(unsigned arch) { return arch == DXV_X86 ? "x86" : arch == DXV_X64 ? "x64" : "arm64"; }

int dxv_in_set(const dxv_case *c, const char *set, unsigned arch) {
    if (!strcmp(set, "smoke")) return (c->smoke_archs & arch) != 0;
    if (!strcmp(set, "games")) return (c->games & arch) != 0;
    if (!strcmp(set, "extra")) return c->extra && (c->archs & arch) != 0;
    return !strcmp(set, "full") && !c->games && !c->extra && (c->archs & arch) != 0;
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
