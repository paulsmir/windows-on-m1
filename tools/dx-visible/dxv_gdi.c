/* dx-visible: the controls. The same picture drawn with GDI, without any
 * DirectX, so that a run first proves its own eyes: visible must be PASS,
 * frozen and transparent must be INVISIBLE. */
#include "dxv_shared.h"

static struct { HDC window, memory; HBITMAP bitmap; uint32_t *bits; } gd;

static HRESULT open_gdi(dxv_context *x) {
    BITMAPINFO bi = {0};
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    dxv_adapter(x, "GDI control", 0, 0, 0);
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)x->width;
    bi.bmiHeader.biHeight = -(LONG)x->height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    gd.window = GetDC(x->hwnd);
    gd.memory = CreateCompatibleDC(gd.window);
    gd.bitmap = CreateDIBSection(gd.window, &bi, DIB_RGB_COLORS, (void **)&gd.bits, NULL, 0);
    if (!gd.memory || !gd.bitmap) return E_OUTOFMEMORY;
    SelectObject(gd.memory, gd.bitmap);
    if (x->fault == 5) { /* almost transparent: at alpha 0 the window would not count as being there */
        SetWindowLongPtrW(x->hwnd, GWL_EXSTYLE, GetWindowLongPtrW(x->hwnd, GWL_EXSTYLE) | WS_EX_LAYERED);
        if (!SetLayeredWindowAttributes(x->hwnd, 0, 1, LWA_ALPHA)) return HRESULT_FROM_WIN32(GetLastError());
    }
    return S_OK;
}

static void polygon(const POINT *points, int n, uint32_t rgb) {
    HBRUSH b = CreateSolidBrush(RGB(rgb >> 16, (rgb >> 8) & 255, rgb & 255));
    HGDIOBJ brush = SelectObject(gd.memory, b), pen = SelectObject(gd.memory, GetStockObject(NULL_PEN));
    Polygon(gd.memory, points, n);
    SelectObject(gd.memory, pen);
    SelectObject(gd.memory, brush);
    DeleteObject(b);
}

static HRESULT draw_gdi(dxv_context *x) {
    POINT p[4];
    p[0].x = p[3].x = p[0].y = p[1].y = 0;
    p[1].x = p[2].x = (LONG)x->width + 1;
    p[2].y = p[3].y = (LONG)x->height + 1;
    polygon(p, 4, DXV_RGB_CLEAR);
    for (unsigned i = 0; i + 2 < x->vertex_count; i += 3) {
        for (unsigned k = 0; k < 3; ++k) {
            p[k].x = (LONG)(x->vertices[i + k].x * (float)x->width + 0.5f);
            p[k].y = (LONG)(x->vertices[i + k].y * (float)x->height + 0.5f);
        }
        polygon(p, 3, x->vertices[i].rgb);
    }
    GdiFlush();
    return S_OK;
}

static HRESULT present_gdi(dxv_context *x) {
    if (x->offline) return S_OK; /* session 0 has no screen to draw on */
    if (!BitBlt(gd.window, 0, 0, (int)x->width, (int)x->height, gd.memory, 0, 0, SRCCOPY)) return HRESULT_FROM_WIN32(GetLastError());
    Sleep(15);
    return S_OK;
}

static HRESULT readback_gdi(dxv_context *x) {
    for (size_t i = 0; i < (size_t)x->width * x->height; ++i) x->pixels[i] = gd.bits[i] & 0xFFFFFFu;
    return S_OK;
}

static void stats_gdi(dxv_context *x, LONG phase) {
    InterlockedOr(&x->s->mode[phase], DXV_MODE_COMPOSED);
    x->s->stats_hr = (LONG)E_NOTIMPL;
}

static void close_gdi(dxv_context *x) {
    if (gd.memory) DeleteDC(gd.memory);
    if (gd.bitmap) DeleteObject(gd.bitmap);
    if (gd.window) ReleaseDC(x->hwnd, gd.window);
}

const dxv_module dxv_module_gdi = {open_gdi, draw_gdi, present_gdi, readback_gdi, stats_gdi, close_gdi};
