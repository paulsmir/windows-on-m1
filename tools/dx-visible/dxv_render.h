/* dx-visible, DXV_RENDER: the scene which each API draws once on the hardware
 * and once with Microsoft's software renderer (WARP). 4 x 5 tiles of 64 pixels;
 * each tile is one feature, all edges lie on pixel borders. */
#ifndef DXV_RENDER_H
#define DXV_RENDER_H
#include "dxv_shared.h"

#define CANVAS 256        /* width */
#define CANVAS_H 320
#define TILE 64
#define TILE_COUNT 20
#define MAX_V 256
#define MAX_I 64
#define MAX_DRAWS 32
#define CLEAR_BYTE 51 /* 0.2, exact in 8 bits */

typedef enum { TEX_WHITE, TEX_MIPS, TEX_SMALL, TEX_BC1, TEX_BC2, TEX_BC3, TEX_BC4, TEX_BC5, TEX_BC6H, TEX_BC7, TEX_565, TEX_5551, TEX_4444, TEX_L8, TEX_COUNT } texture_id;
enum { TILE_DEPTH, TILE_MIP, TILE_BILINEAR, TILE_TRILINEAR, TILE_BLEND, TILE_SCISSOR, TILE_INSTANCES, TILE_INDEX16, TILE_INDEX32, TILE_BC1,
       TILE_BC7 = TILE_BC1 + 6, TILE_565, TILE_5551, TILE_4444, TILE_L8 };
#define TILE_ALPHA_TEST TILE_INSTANCES /* Direct3D 9: this place shows the alpha test */
enum { SAMPLE_POINT, SAMPLE_LINEAR, SAMPLE_TRILINEAR, SAMPLERS };

typedef struct { float x, y, z, w, u, v, r, g, b, a; } scene_vertex; /* x, y in pixels of the canvas */
typedef struct {
    unsigned first, count;    /* vertices, or indices */
    unsigned index;           /* 0 none, 16, 32 */
    int base;                 /* added to each index */
    unsigned instances;       /* > 1: stream 1 moves each one */
    unsigned texture, sampler;
    int blend, depth, alpha_test;
    int scissor[4];           /* left, top, right, bottom */
} scene_draw;
typedef struct { unsigned width, height, levels, blocks, unit; } scene_texture; /* unit: bytes of a block or texel */
typedef struct {
    scene_vertex v[MAX_V];
    unsigned vertices;
    uint16_t i16[MAX_I];
    uint32_t i32[MAX_I];
    unsigned indices;
    float offsets[4][2];      /* pixels, stream 1 */
    scene_draw draws[MAX_DRAWS];
    unsigned draw_count;
    scene_texture textures[TEX_COUNT];
    const uint8_t *data[TEX_COUNT][8];
} scene;

/* tiles: a mask of what the API can draw */
const scene *build_scene(unsigned tiles, int nine);
/* out: CANVAS x CANVAS, R G B A bytes */
struct IDirect3D9;
/* Direct3D 9 on the first adapter, or on Microsoft's software renderer */
HRESULT open_nine(dxv_context *x, HMODULE dll, BOOL warp, struct IDirect3D9 **d3d);
HRESULT render9(dxv_context *x, const scene *s, BOOL warp, uint8_t *out);
unsigned level_pitch(const scene_texture *t, unsigned level);
unsigned level_rows(const scene_texture *t, unsigned level);
#endif
