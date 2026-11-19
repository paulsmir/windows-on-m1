#ifndef AGX_D3D12_RESOLVE_REGION_H
#define AGX_D3D12_RESOLVE_REGION_H
/* C87 (D3D12-C87-resolve-region.md): the geometry of
 * ResourceResolveSubresourceRegion, plain C so host tests run it.
 * mode is D3D12DDI_RESOLVE_MODE (only AVERAGE = 3 is served); the source
 * rectangle is [left, right) x [top, bottom), NULL (has_rect 0) = the whole
 * source; the destination region starts at (dst_x, dst_y) with the
 * rectangle's size. Returns 0 (width 0 = empty, nothing to record) or the
 * refusal: 8 mode, 9 rectangle, 10 destination region. */
typedef struct AGX_D3D12_RESOLVE_REGION {
    unsigned src_x, src_y, dst_x, dst_y, width, height;
} AGX_D3D12_RESOLVE_REGION;

static inline unsigned agx_d3d12_resolve_region(unsigned mode, int has_rect, long left, long top, long right,
                                                long bottom, unsigned src_width, unsigned src_height,
                                                unsigned dst_x, unsigned dst_y, unsigned dst_width,
                                                unsigned dst_height, AGX_D3D12_RESOLVE_REGION *out) {
    long long x0 = 0, y0 = 0, x1 = src_width, y1 = src_height;
    if (mode != 3u) return 8u;
    if (has_rect) {
        x0 = left; y0 = top; x1 = right; y1 = bottom;
        if (x0 < 0 || y0 < 0 || x1 < x0 || y1 < y0 || x1 > (long long)src_width || y1 > (long long)src_height)
            return 9u;
    }
    out->src_x = out->src_y = out->dst_x = out->dst_y = out->width = out->height = 0u;
    if (x1 == x0 || y1 == y0) return 0u;
    if ((long long)dst_x + (x1 - x0) > (long long)dst_width || (long long)dst_y + (y1 - y0) > (long long)dst_height)
        return 10u;
    out->src_x = (unsigned)x0;
    out->src_y = (unsigned)y0;
    out->dst_x = dst_x;
    out->dst_y = dst_y;
    out->width = (unsigned)(x1 - x0);
    out->height = (unsigned)(y1 - y0);
    return 0u;
}
#endif
