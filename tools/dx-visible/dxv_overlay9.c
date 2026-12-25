/* dx-visible, the case "overlay-d3d9": a game's full-screen picture and, over it,
 * the surfaces of an in-game overlay, as Steam's draws them in a Direct3D 9 game
 * (driver log of a real start: textures of 425x135, 128x768 and 512x128 in
 * A8R8G8B8, changed while they are in use, each drawn as one strip of four
 * vertices). The textures are changed in parts and in every way which Direct3D 9
 * has; between two changes in one frame the texture is drawn. The game leaves a
 * scissor rectangle and a small viewport behind, a state block brings them back.
 * Every third frame, the colour of every pixel is compared with a picture
 * computed here; a channel may differ by 3 of 255, alpha is not compared.
 *
 * The case "overlay-d3d9-bars" (EXP3303: a windowed Portal 2, 2560x1600 with 4
 * samples, showed of Steam's message only what lay in the black bar under the
 * 16:9 picture): the back buffer has 4 samples and D24S8, the game's picture
 * leaves a bar above and below, the message lies across its lower edge. Frame n
 * draws the picture and the message in the ways which the bits of n name; the
 * result counts the wrong pixels in the picture and in the bars apart. */
#define COBJMACROS
#include "dxv_render.h"
#include <d3d9.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)
#define CHECK(call) do { hr = (call); if (FAILED(hr)) goto done; } while (0)
#define FVF (D3DFVF_XYZRHW | D3DFVF_TEX1)

enum { PICTURE_DEPTH = 1, PICTURE_BLEND = 2, MESSAGE_DEPTH = 4, BAR_FRAMES = 8 };
enum { BY_DISCARD, BY_MANAGED, BY_SURFACE, BY_TEXTURE, BACKGROUND, LAYERS }; /* how the texture is changed */
enum { MAX_W = 2560, MAX_H = 1600, FRAMES = 12, RING = 7 /* strips; a frame takes three or five, so DISCARD falls anywhere in it */ };
static const char *const layer_name[LAYERS + 1] = {"dynamic", "managed", "updatesurface", "updatetexture", "background", "clear"};

typedef struct { float x, y, z, rhw, u, v; } vertex9;
typedef struct {
    UINT w, h;
    IDirect3DTexture9 *t, *sys;
    uint32_t *px; /* what the texture must hold */
} layer;

typedef struct {
    IDirect3DDevice9 *d;
    IDirect3DSurface9 *back, *little, *read, *single; /* single: the resolved back buffer */
    IDirect3DStateBlock9 *state;
    IDirect3DVertexBuffer9 *ring;
    unsigned at;
    int bars;
    UINT w, h;
    layer l[LAYERS];
    unsigned checks, wrong, wrong_ways; /* wrong_ways, bars: a bit for each way of drawing which came out wrong */
    char text[300];
} rig9;

static uint32_t want[MAX_W * MAX_H];
static uint8_t owner[MAX_W * MAX_H]; /* the last surface at each pixel */

static uint32_t colour(unsigned id, unsigned version, unsigned x, unsigned y) {
    static const unsigned alpha[4] = {255, 128, 0, 200};
    uint32_t v = (x * 73856093u) ^ (y * 19349663u) ^ ((version * 8u + id) * 83492791u);
    v ^= v >> 15;
    v *= 0x2C1B3C6Du;
    v ^= v >> 13;
    return (v & 0xFFFFFFu) | (id == BACKGROUND ? 255u : alpha[(x / 16 + y / 16 + version) & 3]) << 24;
}

static HRESULT change(layer *l, unsigned id, IDirect3DDevice9 *d, unsigned version, const RECT *part) {
    const RECT all = {0, 0, (LONG)l->w, (LONG)l->h}, r = part ? *part : all;
    const DWORD flags = id == BY_DISCARD && !part ? D3DLOCK_DISCARD : 0;
    IDirect3DTexture9 *to = l->sys ? l->sys : l->t;
    IDirect3DSurface9 *a = NULL, *b = NULL;
    D3DLOCKED_RECT lock;
    HRESULT hr;
    CHECK(IDirect3DTexture9_LockRect(to, 0, &lock, part, flags));
    for (LONG y = r.top; y < r.bottom; ++y)
        for (LONG x = r.left; x < r.right; ++x) {
            const uint32_t v = colour(id, version, (unsigned)x, (unsigned)y);
            l->px[(size_t)y * l->w + x] = v;
            ((uint32_t *)((uint8_t *)lock.pBits + (size_t)(y - r.top) * lock.Pitch))[x - r.left] = v;
        }
    CHECK(IDirect3DTexture9_UnlockRect(to, 0));
    if (id == BY_TEXTURE) CHECK(IDirect3DDevice9_UpdateTexture(d, (IDirect3DBaseTexture9 *)l->sys, (IDirect3DBaseTexture9 *)l->t));
    if (id == BY_SURFACE) {
        const POINT at = {r.left, r.top};
        CHECK(IDirect3DTexture9_GetSurfaceLevel(l->sys, 0, &a));
        CHECK(IDirect3DTexture9_GetSurfaceLevel(l->t, 0, &b));
        CHECK(IDirect3DDevice9_UpdateSurface(d, a, &r, b, &at));
    }
done:
    RELEASE(a); RELEASE(b);
    return hr;
}

/* one strip, by DrawPrimitiveUP or from a dynamic buffer which goes round */
static HRESULT strip(rig9 *g, unsigned id, int left, int top, int up) {
    const layer *l = &g->l[id];
    const float x = (float)left - 0.5f, y = (float)top - 0.5f, w = (float)l->w, h = (float)l->h;
    const vertex9 v[4] = {{x, y, 0, 1, 0, 0}, {x + w, y, 0, 1, 1, 0}, {x, y + h, 0, 1, 0, 1}, {x + w, y + h, 0, 1, 1, 1}};
    HRESULT hr;
    void *p;
    CHECK(IDirect3DDevice9_SetTexture(g->d, 0, (IDirect3DBaseTexture9 *)l->t));
    if (up) CHECK(IDirect3DDevice9_DrawPrimitiveUP(g->d, D3DPT_TRIANGLESTRIP, 2, v, sizeof(v[0])));
    else {
        g->at = (g->at + 1) % RING;
        CHECK(IDirect3DVertexBuffer9_Lock(g->ring, g->at * sizeof(v), sizeof(v), &p, g->at ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD));
        memcpy(p, v, sizeof(v));
        CHECK(IDirect3DVertexBuffer9_Unlock(g->ring));
        CHECK(IDirect3DDevice9_SetStreamSource(g->d, 0, g->ring, 0, sizeof(v[0])));
        CHECK(IDirect3DDevice9_DrawPrimitive(g->d, D3DPT_TRIANGLESTRIP, g->at * 4, 2));
    }
    for (int j = 0; j < (int)l->h; ++j)
        for (int i = 0; i < (int)l->w; ++i) {
            const int px = left + i, py = top + j;
            const uint32_t s = l->px[(size_t)j * l->w + i], a = s >> 24;
            uint32_t *to, out = 0;
            if (px < 0 || py < 0 || px >= (int)g->w || py >= (int)g->h) continue;
            to = &want[(size_t)py * g->w + px];
            for (unsigned k = 0; k < 24; k += 8) out |= (((s >> k & 255) * a + (*to >> k & 255) * (255 - a) + 127) / 255) << k;
            *to = out;
            if (a) owner[(size_t)py * g->w + px] = (uint8_t)id;
        }
done:
    return hr;
}

/* the game clears where its viewport and its scissor rectangle meet */
static HRESULT game_clear(rig9 *g, uint32_t value) {
    for (UINT y = 30; y < 90; ++y)
        for (UINT x = 20; x < g->w / 4; ++x) { want[(size_t)y * g->w + x] = value; owner[(size_t)y * g->w + x] = LAYERS; }
    return IDirect3DDevice9_Clear(g->d, 0, NULL, D3DCLEAR_TARGET, 0xFF000000u | value, 1.0f, 0);
}

static UINT bar_rows(const rig9 *g) { return (g->h - g->w * 9 / 16) / 2; }

static HRESULT compare(rig9 *g, unsigned frame) {
    unsigned lost[LAYERS + 1] = {0}, all = 0, in_bars = 0, x0 = 0, y0 = 0;
    uint32_t got = 0;
    D3DLOCKED_RECT lock;
    HRESULT hr;
    if (g->bars) CHECK(IDirect3DDevice9_StretchRect(g->d, g->back, NULL, g->single, NULL, D3DTEXF_NONE));
    CHECK(IDirect3DDevice9_GetRenderTargetData(g->d, g->bars ? g->single : g->back, g->read));
    CHECK(IDirect3DSurface9_LockRect(g->read, &lock, NULL, D3DLOCK_READONLY));
    for (UINT y = 0; y < g->h; ++y)
        for (UINT x = 0; x < g->w; ++x) {
            const uint32_t is = ((const uint32_t *)((const uint8_t *)lock.pBits + (size_t)y * lock.Pitch))[x], must = want[(size_t)y * g->w + x];
            int worst = 0;
            for (unsigned k = 0; k < 24; k += 8) {
                const int e = abs((int)(is >> k & 255) - (int)(must >> k & 255));
                if (e > worst) worst = e;
            }
            if (worst <= 3) continue; /* up to four surfaces blend, each rounds */
            if (!all++) { x0 = x; y0 = y; got = is; }
            in_bars += g->bars && (y < bar_rows(g) || y >= g->h - bar_rows(g));
            ++lost[owner[(size_t)y * g->w + x]];
        }
    CHECK(IDirect3DSurface9_UnlockRect(g->read));
    ++g->checks;
    if (all) {
        g->wrong_ways |= 1u << (frame & 31);
        if (!g->wrong++) {
            size_t used;
            snprintf(g->text, sizeof(g->text), " first:%ux%u-frame%u-at-%u/%u:%06x-not-%06x", g->w, g->h, frame, x0, y0, got & 0xFFFFFF, want[(size_t)y0 * g->w + x0]);
            if (g->bars) snprintf(g->text + strlen(g->text), sizeof(g->text) - strlen(g->text), ",in-picture=%u,in-bars=%u", all - in_bars, in_bars);
            used = strlen(g->text);
            for (unsigned i = 0; i <= LAYERS; ++i)
                if (lost[i] && used < sizeof(g->text)) used += (size_t)snprintf(g->text + used, sizeof(g->text) - used, ",%s=%u", layer_name[i], lost[i]);
        }
    }
done:
    return hr;
}

static HRESULT resources(rig9 *g) {
    static const UINT size[LAYERS][2] = {{425, 135}, {128, 768}, {512, 128}, {300, 90}, {1280, 720}};
    HRESULT hr;
    CHECK(IDirect3DDevice9_GetBackBuffer(g->d, 0, 0, D3DBACKBUFFER_TYPE_MONO, &g->back));
    CHECK(IDirect3DDevice9_CreateRenderTarget(g->d, 160, 100, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &g->little, NULL));
    if (g->bars) CHECK(IDirect3DDevice9_CreateRenderTarget(g->d, g->w, g->h, D3DFMT_A8R8G8B8, D3DMULTISAMPLE_NONE, 0, FALSE, &g->single, NULL));
    CHECK(IDirect3DDevice9_CreateOffscreenPlainSurface(g->d, g->w, g->h, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &g->read, NULL));
    CHECK(IDirect3DDevice9_CreateVertexBuffer(g->d, RING * 4 * sizeof(vertex9), D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, FVF, D3DPOOL_DEFAULT, &g->ring, NULL));
    for (unsigned i = 0; i < LAYERS; ++i) {
        layer *l = &g->l[i];
        l->w = i == BACKGROUND && !g->bars ? g->w : size[i][0];
        l->h = i == BACKGROUND && !g->bars ? g->h : size[i][1];
        l->px = (uint32_t *)calloc((size_t)l->w * l->h, 4);
        if (!l->px) { hr = E_OUTOFMEMORY; goto done; }
        CHECK(IDirect3DDevice9_CreateTexture(g->d, l->w, l->h, 1, i == BY_DISCARD ? D3DUSAGE_DYNAMIC : 0, D3DFMT_A8R8G8B8,
                                             i == BY_MANAGED || i == BACKGROUND ? D3DPOOL_MANAGED : D3DPOOL_DEFAULT, &l->t, NULL));
        if (i == BY_SURFACE || i == BY_TEXTURE)
            CHECK(IDirect3DDevice9_CreateTexture(g->d, l->w, l->h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &l->sys, NULL));
        CHECK(change(l, i, g->d, 0, NULL));
    }
    CHECK(IDirect3DDevice9_CreateStateBlock(g->d, D3DSBT_ALL, &g->state));
done:
    return hr;
}

static void drop(rig9 *g) {
    if (g->d) { IDirect3DDevice9_SetTexture(g->d, 0, NULL); IDirect3DDevice9_SetStreamSource(g->d, 0, NULL, 0, 0); }
    RELEASE(g->state); RELEASE(g->ring); RELEASE(g->read); RELEASE(g->single); RELEASE(g->little); RELEASE(g->back);
    for (unsigned i = 0; i < LAYERS; ++i) { RELEASE(g->l[i].t); RELEASE(g->l[i].sys); free(g->l[i].px); g->l[i].px = NULL; }
}

static HRESULT frame9(rig9 *g, unsigned n) {
    IDirect3DDevice9 *d = g->d;
    const RECT scissor = {20, 30, (LONG)(g->w / 4), (LONG)g->h};
    const D3DVIEWPORT9 part = {0, 0, g->w / 2, 90, 0, 1}, whole = {0, 0, g->w, g->h, 0, 1};
    const int right = (int)g->w - 425, rise = (int)g->h - (int)(n * 135 / 8 < 135 ? n * 135 / 8 : 135); /* the message comes up from below */
    HRESULT hr;
    CHECK(IDirect3DDevice9_BeginScene(d));
    /* the game: a small target, the picture, a part of the screen */
    IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    CHECK(IDirect3DDevice9_SetRenderTarget(d, 0, g->little));
    CHECK(IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET, 0xFF00FF00u, 1.0f, 0));
    CHECK(IDirect3DDevice9_SetRenderTarget(d, 0, g->back));
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, D3DZB_FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, FALSE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
    CHECK(IDirect3DDevice9_SetFVF(d, FVF));
    CHECK(strip(g, BACKGROUND, 0, 0, 0));
    CHECK(IDirect3DDevice9_SetViewport(d, &part));
    CHECK(IDirect3DDevice9_SetScissorRect(d, &scissor));
    IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, TRUE);
    CHECK(game_clear(g, 0x102030u + n * 8));
    /* the overlay */
    CHECK(IDirect3DStateBlock9_Capture(g->state));
    CHECK(IDirect3DDevice9_SetViewport(d, &whole));
    IDirect3DDevice9_SetRenderState(d, D3DRS_SCISSORTESTENABLE, FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(d, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    for (unsigned id = 0; id < BACKGROUND; ++id) {
        static const int at[BACKGROUND][2] = {{0, 0}, {-20, -100}, {130, 140}, {200, 20}};
        const LONG w = (LONG)g->l[id].w, h = (LONG)g->l[id].h, x = (LONG)(n * 37 + id * 11) % (w - 70), y = (LONG)(n * 23 + id * 7) % (h - 40);
        const RECT a = {x, y, x + 67, y + 33}, b = {(w - x) / 2, h - 19, w, h}, c = {0, (h - y) / 2, 5, (h - y) / 2 + 1};
        const int left = id == BY_DISCARD ? right : at[id][0], top = id == BY_DISCARD ? rise : at[id][1];
        if (n % 4 == 3) CHECK(change(&g->l[id], id, d, n * 4 + 1, NULL)); /* now and then all of it */
        CHECK(change(&g->l[id], id, d, n * 4 + 2, &a));
        CHECK(change(&g->l[id], id, d, n * 4 + 3, &b));
        CHECK(strip(g, id, left, top, n & 1));
        if (id == BY_DISCARD || id == BY_TEXTURE) { /* changed and drawn again in the same frame */
            CHECK(change(&g->l[id], id, d, n * 4 + 4, &c));
            CHECK(change(&g->l[id], id, d, n * 4 + 4, &a));
            CHECK(strip(g, id, left - 150, top - 60, !(n & 1)));
        }
    }
    CHECK(IDirect3DStateBlock9_Apply(g->state));
    CHECK(game_clear(g, 0xC0A080u - n * 8)); /* the game goes on with its own viewport and scissor rectangle */
    CHECK(IDirect3DDevice9_EndScene(d));
    if (n % 3 == 2) CHECK(compare(g, n)); /* the frames between run without a wait */
    CHECK(IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL));
done:
    return hr;
}

static void one_texture(IDirect3DDevice9 *d) {
    IDirect3DDevice9_SetRenderState(d, D3DRS_LIGHTING, FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_CULLMODE, D3DCULL_NONE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
    IDirect3DDevice9_SetTextureStageState(d, 0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
}

/* the 16:9 picture, each texel one or 2x2 pixels, as two triangles of a list */
static HRESULT picture(rig9 *g) {
    const layer *l = &g->l[BACKGROUND];
    const UINT top = bar_rows(g), scale = g->w / l->w;
    const float x = -0.5f, y = (float)top - 0.5f, w = (float)g->w, h = (float)(l->h * scale);
    const vertex9 v[6] = {{x, y, 0, 1, 0, 0}, {x + w, y, 0, 1, 1, 0}, {x, y + h, 0, 1, 0, 1},
                          {x + w, y, 0, 1, 1, 0}, {x + w, y + h, 0, 1, 1, 1}, {x, y + h, 0, 1, 0, 1}};
    HRESULT hr;
    CHECK(IDirect3DDevice9_SetTexture(g->d, 0, (IDirect3DBaseTexture9 *)l->t));
    CHECK(IDirect3DDevice9_DrawPrimitiveUP(g->d, D3DPT_TRIANGLELIST, 2, v, sizeof(v[0])));
    for (UINT j = 0; j < l->h * scale; ++j)
        for (UINT i = 0; i < g->w; ++i) {
            want[(size_t)(top + j) * g->w + i] = l->px[(size_t)(j / scale) * l->w + i / scale] & 0xFFFFFF;
            owner[(size_t)(top + j) * g->w + i] = BACKGROUND;
        }
done:
    return hr;
}

static HRESULT frame_bars(rig9 *g, unsigned n) {
    IDirect3DDevice9 *d = g->d;
    HRESULT hr;
    CHECK(IDirect3DDevice9_BeginScene(d));
    CHECK(IDirect3DDevice9_Clear(d, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, 0xFF000000u, 1.0f, 0));
    memset(want, 0, (size_t)g->w * g->h * sizeof(want[0]));
    memset(owner, LAYERS, (size_t)g->w * g->h);
    one_texture(d);
    CHECK(IDirect3DDevice9_SetFVF(d, FVF));
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZWRITEENABLE, TRUE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_SRCBLEND, D3DBLEND_SRCALPHA);
    IDirect3DDevice9_SetRenderState(d, D3DRS_DESTBLEND, D3DBLEND_INVSRCALPHA);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, n & PICTURE_DEPTH ? D3DZB_TRUE : D3DZB_FALSE);
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, (n & PICTURE_BLEND) != 0); /* its alpha is 255 */
    CHECK(picture(g));
    IDirect3DDevice9_SetRenderState(d, D3DRS_ZENABLE, n & MESSAGE_DEPTH ? D3DZB_TRUE : D3DZB_FALSE); /* at the picture's own depth */
    IDirect3DDevice9_SetRenderState(d, D3DRS_ALPHABLENDENABLE, TRUE);
    CHECK(strip(g, BY_MANAGED, 0, (int)g->h - 768, 0));
    CHECK(strip(g, BY_SURFACE, 200, -20, 0)); /* across the upper edge */
    CHECK(strip(g, BY_DISCARD, (int)g->w - 425, (int)g->h - 135, 0));
    CHECK(IDirect3DDevice9_EndScene(d));
    CHECK(compare(g, n));
    CHECK(IDirect3DDevice9_Present(d, NULL, NULL, NULL, NULL));
done:
    return hr;
}

static HRESULT run9(dxv_context *x, BOOL warp, rig9 *g) {
    static const UINT sizes[2][3][2] = {{{640, 400}, {960, 600}, {640, 400}}, {{1280, 800}, {MAX_W, MAX_H}}};
    HMODULE dll = dxv_load(L"d3d9.dll");
    HWND hwnd = NULL;
    IDirect3D9 *d3d = NULL;
    D3DPRESENT_PARAMETERS pp = {0};
    HRESULT hr = E_NOINTERFACE;
    if (!dll) return hr;
    hwnd = CreateWindowExW(0, L"STATIC", L"dx-visible", WS_POPUP, 0, 0, 640, 400, NULL, NULL, GetModuleHandleW(NULL), NULL); /* never shown */
    CHECK(open_nine(x, dll, warp, &d3d));
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.hDeviceWindow = hwnd;
    pp.Windowed = TRUE;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    g->bars = x->c->samples > 1;
    if (g->bars) {
        pp.MultiSampleType = (D3DMULTISAMPLE_TYPE)x->c->samples;
        pp.EnableAutoDepthStencil = TRUE;
        pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    }
    for (unsigned s = 0; s < (g->bars ? 2u : 3u); ++s) {
        pp.BackBufferWidth = g->w = sizes[g->bars][s][0];
        pp.BackBufferHeight = g->h = sizes[g->bars][s][1];
        if (!s) CHECK(IDirect3D9_CreateDevice(d3d, 0, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &g->d));
        else CHECK(IDirect3DDevice9_Reset(g->d, &pp));
        CHECK(resources(g));
        for (unsigned n = 0; n < (unsigned)(g->bars ? BAR_FRAMES : FRAMES); ++n) CHECK(g->bars ? frame_bars(g, n) : frame9(g, n));
        drop(g);
    }
done:
    drop(g);
    RELEASE(g->d); RELEASE(d3d);
    if (hwnd) DestroyWindow(hwnd);
    return hr;
}

HRESULT dxv_overlay9(dxv_context *x) {
    static rig9 g[2];
    char reference[40];
    HRESULT hr, ran;
    dxv_stage_set(x, DXV_STAGE_DRAW);
    hr = run9(x, FALSE, &g[0]);
    if (FAILED(hr)) return hr;
    dxv_stage_set(x, DXV_STAGE_CHECK);
    ran = run9(x, TRUE, &g[1]);
    if (FAILED(ran)) snprintf(reference, sizeof(reference), "hr=0x%08lx", (unsigned long)ran);
    else snprintf(reference, sizeof(reference), "%u of %u wrong", g[1].wrong, g[1].checks);
    snprintf(x->s->tiles, sizeof(x->s->tiles), "overlay: %u of %u pictures wrong%s ways=0x%02x (reference: %s%s)", g[0].wrong, g[0].checks, g[0].text, g[0].wrong_ways, reference, g[1].text);
    /* a statement which the reference does not bear out either says nothing about the driver */
    x->s->compared = g[0].wrong && g[1].wrong ? 0 : g[0].wrong ? 2 : 1;
    return S_OK;
}
