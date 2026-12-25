#include "dxv_pattern.h"
#include <math.h>

static const uint32_t markers[8] = {0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFF00u,
                                    0x00FFFFu, 0xFF00FFu, 0xFFFFFFu, 0x000000u};
#define TOLERANCE 40

static int channel(uint32_t c, int shift) { return (int)((c >> shift) & 255u); }

int dxv_near(uint32_t a, uint32_t b) {
    for (int shift = 0; shift <= 16; shift += 8) {
        int d = channel(a, shift) - channel(b, shift);
        if (d > TOLERANCE || d < -TOLERANCE) return 0;
    }
    return 1;
}

float dxv_to_linear(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
float dxv_to_srgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1.0f / 2.4f) - 0.055f; }

int dxv_after(uint16_t a, uint16_t b) {
    uint16_t d = (uint16_t)(a - b);
    return d != 0 && d < 0x8000u;
}

static void put(dxv_vertex **v, double x, double y, uint32_t rgb) {
    (*v)->x = (float)x;
    (*v)->y = (float)y;
    (*v)->rgb = rgb;
    ++*v;
}

static void cell(dxv_vertex **v, int col, int row, int cols, uint32_t rgb) {
    const double x0 = (double)col / DXV_COLS, x1 = (double)(col + cols) / DXV_COLS;
    const double y0 = (double)row / DXV_ROWS, y1 = (double)(row + 1) / DXV_ROWS;
    put(v, x0, y0, rgb); put(v, x1, y0, rgb); put(v, x1, y1, rgb);
    put(v, x0, y0, rgb); put(v, x1, y1, rgb); put(v, x0, y1, rgb);
}

static void bits(dxv_vertex **v, int row, uint16_t value) {
    for (int i = 0; i < 16; ++i)
        cell(v, i, row, 1, (value >> (15 - i)) & 1 ? DXV_RGB_ONE : DXV_RGB_ZERO);
}

unsigned dxv_build(uint16_t counter, uint16_t nonce, dxv_vertex out[DXV_MAX_VERTICES]) {
    dxv_vertex *v = out;
    for (int i = 0; i < 8; ++i) cell(&v, 2 * i, 0, 2, markers[i]);
    bits(&v, 2, nonce);
    bits(&v, 3, counter);
    bits(&v, 4, (uint16_t)~counter);
    put(&v, 8.0 / DXV_COLS, 6.0 / DXV_ROWS, DXV_RGB_TRIANGLE);
    put(&v, 12.0 / DXV_COLS, 9.0 / DXV_ROWS, DXV_RGB_TRIANGLE);
    put(&v, 4.0 / DXV_COLS, 9.0 / DXV_ROWS, DXV_RGB_TRIANGLE);
    return (unsigned)(v - out);
}

static uint32_t at(dxv_sampler sample, void *user, double col, double row) {
    return sample(user, col / DXV_COLS, row / DXV_ROWS) & 0xFFFFFFu;
}

static int markers_match(dxv_sampler sample, void *user, double row, int swapped) {
    for (int i = 0; i < DXV_COLS; ++i) {
        uint32_t want = markers[i / 2];
        if (swapped) want = ((want & 0xFFu) << 16) | (want & 0xFF00u) | (want >> 16);
        if (!dxv_near(at(sample, user, i + 0.5, row), want)) return 0;
    }
    return 1;
}

/* 0 if a cell is neither the colour of a one nor that of a zero. */
static int read_bits(dxv_sampler sample, void *user, int row, uint16_t *value) {
    *value = 0;
    for (int i = 0; i < 16; ++i) {
        const uint32_t c = at(sample, user, i + 0.5, row + 0.5);
        if (dxv_near(c, DXV_RGB_ONE)) *value |= (uint16_t)(1u << (15 - i));
        else if (!dxv_near(c, DXV_RGB_ZERO)) return 0;
    }
    return 1;
}

dxv_decoded dxv_decode(dxv_sampler sample, void *user, uint16_t nonce) {
    dxv_decoded r = {DXV_PIC_OTHER, 0, 0, 0};
    uint16_t complement = 0;
    int uniform = 1;
    const uint32_t first = at(sample, user, 0.5, 0.5);
    r.centre_rgb = at(sample, user, 8.0, 4.5);
    for (int row = 0; row < DXV_ROWS; ++row)
        for (int col = 0; col < DXV_COLS; ++col)
            if (!dxv_near(at(sample, user, col + 0.5, row + 0.5), first)) uniform = 0;
    if (uniform) {
        r.pic = dxv_near(first, DXV_RGB_CURTAIN) ? DXV_PIC_TRANSPARENT
              : dxv_near(first, 0) ? DXV_PIC_BLACK
              : dxv_near(first, DXV_RGB_CLEAR) ? DXV_PIC_CLEAR_ONLY : DXV_PIC_UNIFORM;
        return r;
    }
    if (!markers_match(sample, user, 0.5, 0)) {
        if (markers_match(sample, user, 0.5, 1)) r.pic = DXV_PIC_CHANNELS;
        else if (markers_match(sample, user, DXV_ROWS - 0.5, 0)) r.pic = DXV_PIC_FLIPPED;
        return r;
    }
    if (!read_bits(sample, user, 2, &r.nonce)) return r;
    if (r.nonce != nonce) { r.pic = DXV_PIC_WRONG_CASE; return r; }
    if (!read_bits(sample, user, 3, &r.counter) || !read_bits(sample, user, 4, &complement)) return r;
    if ((uint16_t)~complement != r.counter) { r.pic = DXV_PIC_TORN; return r; }
    /* inside near the base and near the apex; outside beside the apex */
    if (!dxv_near(at(sample, user, 8.0, 8.5), DXV_RGB_TRIANGLE) || !dxv_near(at(sample, user, 8.0, 6.8), DXV_RGB_TRIANGLE) ||
        !dxv_near(at(sample, user, 5.5, 6.5), DXV_RGB_CLEAR) || !dxv_near(at(sample, user, 10.5, 6.5), DXV_RGB_CLEAR)) {
        r.pic = DXV_PIC_NO_TRIANGLE;
        return r;
    }
    r.pic = DXV_PIC_VALID;
    return r;
}

const char *dxv_pic_name(dxv_pic pic) {
    static const char *const names[DXV_PIC_COUNT] = {
        "none", "valid", "transparent", "black", "clear-only", "uniform", "channels-swapped",
        "upside-down", "torn", "wrong-case", "no-triangle", "other"};
    return (unsigned)pic < DXV_PIC_COUNT ? names[pic] : "?";
}
