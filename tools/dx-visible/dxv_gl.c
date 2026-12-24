/* dx-visible: OpenGL through opengl32.dll and whatever ICD the driver has registered. */
#include "dxv_shared.h"
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>

static struct {
    HMODULE dll;
    HDC dc;
    HGLRC rc;
    HGLRC (WINAPI *CreateContext)(HDC);
    BOOL (WINAPI *MakeCurrent)(HDC, HGLRC);
    BOOL (WINAPI *DeleteContext)(HGLRC);
    void (APIENTRY *ClearColor)(GLclampf, GLclampf, GLclampf, GLclampf);
    void (APIENTRY *Clear)(GLbitfield);
    void (APIENTRY *Begin)(GLenum);
    void (APIENTRY *End)(void);
    void (APIENTRY *Color4ub)(GLubyte, GLubyte, GLubyte, GLubyte);
    void (APIENTRY *Vertex2f)(GLfloat, GLfloat);
    void (APIENTRY *Viewport)(GLint, GLint, GLsizei, GLsizei);
    void (APIENTRY *ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *);
    const GLubyte *(APIENTRY *GetString)(GLenum);
    GLenum (APIENTRY *GetError)(void);
} gl;

static HRESULT last_error(void) {
    const DWORD e = GetLastError();
    return e ? HRESULT_FROM_WIN32(e) : E_FAIL;
}

static HRESULT open_gl(dxv_context *x) {
    PIXELFORMATDESCRIPTOR pfd = {0};
    int format;
    char name[128];
    HRESULT hr = S_OK;
    dxv_stage_set(x, DXV_STAGE_LOAD);
    gl.dll = dxv_load(L"opengl32.dll");
    if (!gl.dll) return last_error();
#define GET(field, symbol) \
    if ((*(void **)&gl.field = (void *)GetProcAddress(gl.dll, symbol)) == NULL) hr = E_NOINTERFACE
    GET(CreateContext, "wglCreateContext");
    GET(MakeCurrent, "wglMakeCurrent");
    GET(DeleteContext, "wglDeleteContext");
    GET(ClearColor, "glClearColor");
    GET(Clear, "glClear");
    GET(Begin, "glBegin");
    GET(End, "glEnd");
    GET(Color4ub, "glColor4ub");
    GET(Vertex2f, "glVertex2f");
    GET(Viewport, "glViewport");
    GET(ReadPixels, "glReadPixels");
    GET(GetString, "glGetString");
    GET(GetError, "glGetError");
#undef GET
    if (FAILED(hr)) return hr;
    dxv_stage_set(x, DXV_STAGE_SWAPCHAIN);
    gl.dc = GetDC(x->hwnd);
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    format = ChoosePixelFormat(gl.dc, &pfd);
    if (!format || !SetPixelFormat(gl.dc, format, &pfd)) return last_error();
    dxv_stage_set(x, DXV_STAGE_DEVICE);
    gl.rc = gl.CreateContext(gl.dc);
    if (!gl.rc || !gl.MakeCurrent(gl.dc, gl.rc)) return last_error();
    {
        const char *vendor = (const char *)gl.GetString(GL_VENDOR), *renderer = (const char *)gl.GetString(GL_RENDERER);
        snprintf(name, sizeof(name), "%s / %s", vendor ? vendor : "?", renderer ? renderer : "?");
        dxv_adapter(x, name, 0, 0, 0);
    }
    return S_OK;
}

static HRESULT draw_gl(dxv_context *x) {
    const GLfloat clear = (DXV_RGB_CLEAR & 255) / 255.0f;
    gl.Viewport(0, 0, (GLsizei)x->width, (GLsizei)x->height);
    gl.ClearColor(clear, clear, clear, 1.0f);
    gl.Clear(GL_COLOR_BUFFER_BIT);
    gl.Begin(GL_TRIANGLES);
    for (unsigned i = 0; i < x->vertex_count; ++i) {
        const dxv_vertex *v = &x->vertices[i];
        gl.Color4ub((GLubyte)(v->rgb >> 16), (GLubyte)(v->rgb >> 8), (GLubyte)v->rgb, 255);
        gl.Vertex2f(v->x * 2.0f - 1.0f, 1.0f - v->y * 2.0f);
    }
    gl.End();
    return gl.GetError() == GL_NO_ERROR ? S_OK : E_FAIL;
}

static HRESULT present_gl(dxv_context *x) {
    (void)x;
    return SwapBuffers(gl.dc) ? S_OK : last_error();
}

static HRESULT readback_gl(dxv_context *x) {
    BYTE *raw = (BYTE *)malloc((size_t)x->width * x->height * 4);
    if (!raw) return E_OUTOFMEMORY;
    gl.ReadPixels(0, 0, (GLsizei)x->width, (GLsizei)x->height, GL_RGBA, GL_UNSIGNED_BYTE, raw);
    for (UINT y = 0; y < x->height; ++y)
        for (UINT i = 0; i < x->width; ++i) {
            const BYTE *p = raw + ((size_t)(x->height - 1 - y) * x->width + i) * 4;
            x->pixels[(size_t)y * x->width + i] = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
        }
    free(raw);
    return gl.GetError() == GL_NO_ERROR ? S_OK : E_FAIL;
}

static void stats_gl(dxv_context *x, LONG phase) {
    InterlockedOr(&x->s->mode[phase], DXV_MODE_UNKNOWN);
    x->s->stats_hr = (LONG)E_NOTIMPL;
}

static void close_gl(dxv_context *x) {
    if (gl.rc) {
        gl.MakeCurrent(NULL, NULL);
        gl.DeleteContext(gl.rc);
    }
    if (gl.dc) ReleaseDC(x->hwnd, gl.dc);
}

const dxv_module dxv_module_gl = {open_gl, draw_gl, present_gl, readback_gl, stats_gl, close_gl};
