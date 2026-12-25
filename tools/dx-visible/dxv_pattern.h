/* dx-visible: the test picture and its decoder. Pure C, no Windows headers:
 * the host test (tests/test_dx_visible.py) compiles this file as it is.
 *
 * The picture is a 16 x 9 grid of cells in normalised window coordinates, so
 * one definition serves 1280x720 and full screen:
 *   row 0     eight marker colours, two cells each: channel order, orientation
 *   row 2     nonce of the case, 16 bits: the picture belongs to this case
 *   row 3     frame counter, 16 bits, column 0 = bit 15
 *   row 4     complement of row 3: a torn or blended counter is recognised
 *   rows 6-8  one triangle, apex up
 * Everything else is the clear colour. All of it but the clear is geometry. */
#ifndef DXV_PATTERN_H
#define DXV_PATTERN_H
#include <stdint.h>

#define DXV_COLS 16
#define DXV_ROWS 9
#define DXV_MAX_VERTICES 400

/* 0x00RRGGBB */
#define DXV_RGB_CLEAR 0x404040u
#define DXV_RGB_ONE 0x00C800u
#define DXV_RGB_ZERO 0xC80000u
#define DXV_RGB_TRIANGLE 0xFF8000u
#define DXV_RGB_CURTAIN 0x7828A0u /* the runner's own window behind the test window */

typedef struct { float x, y; uint32_t rgb; } dxv_vertex; /* x, y in 0..1, y down */

typedef enum {
    DXV_PIC_NONE = 0,     /* no picture was taken */
    DXV_PIC_VALID,        /* this case's picture, counter is good */
    DXV_PIC_TRANSPARENT,  /* the curtain behind the window is seen instead */
    DXV_PIC_BLACK,
    DXV_PIC_CLEAR_ONLY,   /* the clear arrived, no geometry */
    DXV_PIC_UNIFORM,      /* one colour that is none of the above */
    DXV_PIC_CHANNELS,     /* red and blue exchanged */
    DXV_PIC_FLIPPED,      /* upside down */
    DXV_PIC_TORN,         /* counter and complement disagree */
    DXV_PIC_WRONG_CASE,   /* a valid picture of another case */
    DXV_PIC_NO_TRIANGLE,  /* blocks are right, the triangle is not */
    DXV_PIC_OTHER,        /* something else is on the screen */
    DXV_PIC_COUNT
} dxv_pic;

typedef struct { dxv_pic pic; uint16_t counter, nonce; uint32_t centre_rgb; } dxv_decoded;

/* Returns the colour 0x00RRGGBB at a normalised position. */
typedef uint32_t (*dxv_sampler)(void *user, double x, double y);

/* Triangle list, clockwise on screen. Returns the number of vertices. */
unsigned dxv_build(uint16_t counter, uint16_t nonce, dxv_vertex out[DXV_MAX_VERTICES]);
dxv_decoded dxv_decode(dxv_sampler sample, void *user, uint16_t nonce);
const char *dxv_pic_name(dxv_pic pic);
int dxv_near(uint32_t a, uint32_t b);
/* one channel, 0..1, by the sRGB transfer function and back */
float dxv_to_linear(float encoded);
float dxv_to_srgb(float linear);
/* a is after b, modulo 65536 */
int dxv_after(uint16_t a, uint16_t b);
#endif
