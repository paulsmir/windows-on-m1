/* dx-visible: what the test process (child) tells the runner, through a named
 * mapping. Fixed-size fields only: an x86 child talks to an arm64 runner. */
#ifndef DXV_SHARED_H
#define DXV_SHARED_H
#include <windows.h>
#include "dxv_cases.h"
#include "dxv_pattern.h"
#include "dxv_verdict.h"

#define DXV_MAGIC 0x31565844u
#define DXV_EXIT_REFUSED 10
#define DXV_EXIT_WATCHDOG 98
#define DXV_EXIT_ORPHAN 99

typedef struct {
    volatile LONG magic, bytes;
    volatile LONG stage;        /* index into dxv_stage_name */
    volatile LONG hr;           /* first failure */
    volatile LONG presents, present_failures, occluded, resets, counter;
    volatile LONG phase;        /* runner -> child: 0 before, 1 during the captures, 2 stop */
    volatile LONG mode[2];      /* DXV_MODE_* seen in phase 0 and 1 */
    volatile LONG fullscreen;   /* the runtime says so */
    volatile LONG stats_hr, stats_count, present_count_first, present_count_last, refresh_first, refresh_last;
    volatile LONG readback, readback_hr; /* dxv_pic of the child's own last frame */
    volatile LONG vendor, device, software;
    volatile LONG width, height;
    volatile LONG64 hwnd;
    char adapter[128];
    volatile LONG full_mode[2]; /* the display mode which the child saw while it was in full screen */
    volatile LONG focus;        /* DXV_ALT_TAB: 1 the child asks the runner to take the foreground, 2 taken, 3 the child is back */
    volatile LONG lost;         /* DXV_ALT_TAB: the runtime reported the loss */
    volatile LONG hdr10;        /* CheckColorSpaceSupport(HDR10): 0 not asked, 1 no, 2 yes */
    volatile LONG compared;     /* DXV_RENDER: 1 all tiles as the reference, 2 a tile differs */
    char tiles[640];            /* DXV_RENDER: "name=difference/tolerance ..." */
    volatile LONG hold;         /* a frame of two presents: 1 the runner asks for a whole frame, 2 it is presented and the child waits, 0 go on */
    char modes[640];            /* exclusive R5G6B5: the mode counts, the listed sizes and the call that failed */
} dxv_shared;

typedef enum {
    DXV_STAGE_START, DXV_STAGE_WINDOW, DXV_STAGE_LOAD, DXV_STAGE_DEVICE, DXV_STAGE_CHECK, DXV_STAGE_SHADERS,
    DXV_STAGE_SWAPCHAIN, DXV_STAGE_FULLSCREEN, DXV_STAGE_TARGETS, DXV_STAGE_DRAW, DXV_STAGE_PRESENT,
    DXV_STAGE_READBACK, DXV_STAGE_CLOSE, DXV_STAGE_DONE, DXV_STAGE_COUNT
} dxv_stage;

typedef struct {
    const dxv_case *c;
    dxv_shared *s;
    HWND hwnd;
    UINT width, height;     /* the back buffer: the client size but for DXV_SMALL_BACK */
    uint16_t nonce;
    int fault;              /* after five presents: 1 crash, 2 hang, 3 refuse, 4 stop counting; 5 transparent window (GDI) */
    float view[4];          /* where the picture lies in the back buffer: left, top, width, height, 0..1 */
    HWND second;            /* DXV_OTHER_WINDOW, DXV_TWO_CHAINS: a small window of its own */
    RECT place;             /* the window's own place, for the way back from full screen */
    LONG style;
    int offline;            /* no runner, no screen: only the drawing is checked */
    dxv_vertex vertices[DXV_MAX_VERTICES];
    unsigned vertex_count;
    /* the frame read back by the API module, top row first, 0x00RRGGBB */
    uint32_t *pixels;
} dxv_context;

/* One API. Every call returns the HRESULT of the first failing step and sets
 * the stage before each step. */
typedef struct {
    HRESULT (*open)(dxv_context *x);
    /* draws x->vertices over the clear colour */
    HRESULT (*draw)(dxv_context *x);
    HRESULT (*present)(dxv_context *x);
    /* reads the frame just drawn, before it is presented, into x->pixels */
    HRESULT (*readback)(dxv_context *x);
    void (*stats)(dxv_context *x, LONG phase);
    void (*close)(dxv_context *x);
} dxv_module;

extern const dxv_module dxv_module_d3d9;
extern const dxv_module dxv_module_d3d8;
extern const dxv_module dxv_module_dxgi; /* D3D10, D3D11, D3D12 */
extern const dxv_module dxv_module_gl;
extern const dxv_module dxv_module_gdi;

static __inline void dxv_stage_set(dxv_context *x, dxv_stage stage) { InterlockedExchange(&x->s->stage, stage); }
HMODULE dxv_load(const wchar_t *name); /* from System32 only */
void dxv_adapter(dxv_context *x, const char *name, DWORD vendor, DWORD device, int software);
void dxv_count_stats(dxv_context *x, HRESULT hr, UINT presents, UINT refreshes);
/* gives the window the foreground, as exclusive full screen needs it */
void dxv_foreground(HWND hwnd);
void dxv_wait(DWORD ms); /* answers messages */
/* DXV_ALT_TAB: the runner's window takes the focus, or gives it back */
void dxv_focus_away(dxv_context *x);
void dxv_focus_back(dxv_context *x);
/* the case is in full screen: the display mode as this process sees it */
void dxv_note_mode(dxv_context *x);
/* s->modes: one more word; cut at the end of the field, never beyond it */
void dxv_mode_word(dxv_context *x, const char *format, ...);
void dxv_window_back(dxv_context *x); /* place, size and frame as before full screen */
HWND dxv_second_window(dxv_context *x);
/* the full-screen size which the case asks for, else the desktop's */
void dxv_full_size(const dxv_case *c, UINT *width, UINT *height);
int dxv_goes_full(const dxv_case *c);
/* the picture by the processor: 32 bits per pixel, blue in the lowest byte, or red if swap */
void dxv_raster(const dxv_context *x, void *bits, size_t pitch, UINT width, UINT height, int swap);
/* DXV_RENDER, dxv_render.c and dxv_render9.c */
HRESULT dxv_render(dxv_context *x);
HRESULT dxv_next(dxv_context *x); /* the cases "next-", dxv_next.c */
HRESULT dxv_video(dxv_context *x); /* the cases "video-", dxv_video.c */
HRESULT dxv_share(dxv_context *x); /* the cases "share-", dxv_share.c */
HRESULT dxv_overlay9(dxv_context *x); /* the case "overlay-d3d9", dxv_overlay9.c */
int dxv_video_peer_main(int argc, wchar_t **argv); /* the other process of "video-shared" */
void dxv_pump(void);

int dxv_child_main(int argc, wchar_t **argv);
int dxv_offline_main(int argc, wchar_t **argv);
#endif
