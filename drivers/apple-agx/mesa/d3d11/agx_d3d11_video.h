/*
 * The D3D11 video processor over the D3D10 frontend.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AGX_D3D11_VIDEO_H
#define AGX_D3D11_VIDEO_H

/* On by default; APPLE_AGX_D3D11_VIDEO_PROCESSOR=0 keeps the video function
 * table of the "nothing supported" stubs (agx_d3d11_video_ddi.inc). */
bool AgxD3d11VideoProcessorEnabled(void);

/* The video processor's bits of CheckFormatSupport. */
UINT AgxD3d11VideoFormatSupport(DXGI_FORMAT format);

/* Replaces the video processor entries of the stub table. */
void AgxD3d11VideoProcessorFill(D3DWDDM2_0DDI_VIDEODEVICEFUNCS *funcs);

#endif /* AGX_D3D11_VIDEO_H */
