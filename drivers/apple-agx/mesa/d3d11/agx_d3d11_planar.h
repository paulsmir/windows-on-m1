/*
 * Planar 4:2:0 textures (NV12, P010, P016) over the D3D10 frontend; include
 * after the frontend's State.h.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AGX_D3D11_PLANAR_H
#define AGX_D3D11_PLANAR_H

#include "agx_video_math.h"

/* On by default; APPLE_AGX_D3D11_PLANAR=0 answers "not supported" for the
 * planar formats. */
bool AgxD3d11PlanarEnabled(void);

/* An environment switch that is on unless it is "0". */
static inline bool
AgxD3d11SwitchOn(const char *name)
{
   char value[4];
   DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
   return !(length == 1 && value[0] == '0');
}

/* A receipt of the first uses of a feature per process, then of the powers
 * of two. */
extern "C" VOID AgxD3d10WindowsDiagnostic(PCSTR Stage, HRESULT Status,
                                          const UINT *Values, UINT Count);
static inline void
AgxD3d11Receipt(volatile LONG *count, const char *what, const UINT *values, UINT n)
{
   const LONG calls = InterlockedIncrement(count);
   if (calls <= 4 || (calls & (calls - 1)) == 0)
      AgxD3d10WindowsDiagnostic(what, S_OK, values, n);
}

struct AgxPlanarMap {
   uint8_t *client;         /* luma rows, then chroma rows, at one pitch */
   size_t pitch, bytes;
   uint8_t *plane[2];       /* the planes' own maps while mapped */
   size_t plane_pitch[2];
   bool mapped, write;
   bool current;            /* client holds what the planes hold */
};

/* The runtime's private resource memory of a planar resource. `outer` is
 * what generic code sees: a texture without a pipe resource, so an entry
 * without a planar path refuses it. */
struct AgxPlanar {
   Resource outer;
   Resource plane[2];
   struct agx_video_planes layout;
   AgxPlanarMap *maps;         /* one per array slice */
};
static_assert(offsetof(AgxPlanar, outer) == 0, "CastResource reads the outer resource");


static inline AgxPlanar *
AgxD3d11Planar(const Resource *resource)
{
   return resource ? static_cast<AgxPlanar *>(resource->agx_planar) : NULL;
}

/* Replaces the entries of a filled D3D11 table that take planar resources
 * by wrappers calling the filled ones for each plane. */
void AgxD3d11PlanarHook(D3D11DDI_DEVICEFUNCS *funcs);

/* A view of a planar resource: its format decides the plane, and a WDDM 2.0
 * PlaneSlice other than 0 must name the same one. */
bool AgxD3d11PlanarSlice(D3D10DDI_HRESOURCE resource, DXGI_FORMAT view, UINT slice);

/* Plane p of a texture copy: both resources planar and of one format,
 * positions and box on whole chroma texels. */
struct AgxPlanarCopy {
   D3D10DDI_HRESOURCE dst, src;
   UINT x, y;
   D3D10_DDI_BOX storage;
   const D3D10_DDI_BOX *box;
};
bool AgxD3d11PlanarResource(D3D10DDI_HRESOURCE resource);
bool AgxD3d11PlanarCopy(UINT plane, D3D10DDI_HRESOURCE dst, UINT x, UINT y,
                        D3D10DDI_HRESOURCE src, const D3D10_DDI_BOX *box, AgxPlanarCopy *out);

#endif /* AGX_D3D11_PLANAR_H */
