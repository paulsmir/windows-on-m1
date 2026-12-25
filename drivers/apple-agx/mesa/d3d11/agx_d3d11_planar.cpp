/*
 * Planar 4:2:0 textures: NV12, P010 and P016.
 *
 * WINDOWS CONTRACT (Microsoft Learn, DXGI_FORMAT): a W x H luma plane viewed
 * as R8/R16 and a W/2 x H/2 plane of Cb,Cr pairs viewed as R8G8/R16G16, W
 * and H even; CPU access and initial data see the chroma rows after the H
 * luma rows at the same row pitch.
 *
 * AGX CONTRACT: the texture unit reads and the render and compute paths
 * write each plane as an ordinary R8/RG8/R16/RG16 texture.
 *
 * TRANSLATION: a planar resource is a private object holding two complete
 * frontend resources, one per plane, and every entry that takes a resource
 * runs the frontend's implementation for each plane or for the plane the
 * view format names.
 *
 * A shared one (D3D11_RESOURCE_MISC_SHARED, with a keyed mutex or an NT handle
 * too: the runtime keeps those to itself) has both planes in one linear
 * allocation (umd_planar_share.h), which `outer` owns; the planes are ordinary
 * textures over it, in the creating device and in every device that opens it.
 *
 * SPDX-License-Identifier: MIT
 */
#include "gallium/frontends/d3d10umd/Device.h"
#include "gallium/frontends/d3d10umd/Format.h"
#include "gallium/frontends/d3d10umd/Resource.h"
#include "gallium/frontends/d3d10umd/State.h"

#include <mutex>

#include "agx_d3d11_ddi.h"
#include "agx_d3d11_planar.h"
#include "agx_d3d11_video.h"

extern "C" BOOL AgxD3d10WindowsDiagnosticSwitch(const char *Name);

namespace {

void
refuse_from(const char *origin, D3D10DDI_HDEVICE hDevice, const char *what, HRESULT hr, UINT a, UINT b)
{
   UINT values[2] = {a, b};
   AgxD3d10WindowsDiagnostic(what, hr, values, 2u);
   AgxSetErrorWithOrigin(hDevice, hr, origin, __LINE__);
}
#define refuse(...) refuse_from(__func__, __VA_ARGS__)

/* Bytes of a luma texel; 0 for every other format. */
UINT
planar_component(DXGI_FORMAT format)
{
   switch (format) {
   case DXGI_FORMAT_NV12: return 1u;
   case DXGI_FORMAT_P010:
   case DXGI_FORMAT_P016: return 2u;
   default: return 0u;
   }
}

AgxPlanar *
planar_from(D3D10DDI_HRESOURCE hResource)
{
   Resource *resource = CastResource(hResource);
   return AgxD3d11Planar(resource);
}

D3D10DDI_HRESOURCE
plane_handle(AgxPlanar *planar, UINT p)
{
   D3D10DDI_HRESOURCE handle;
   handle.pDrvPrivate = &planar->plane[p];
   return handle;
}

/* The plane a view format names, by the list in the DXGI_FORMAT documentation:
 * one channel luma, two channels chroma; R32_UINT, which shaders may also
 * read, names the 16-bit chroma of an unordered access view. */
bool
planar_view_plane(const AgxPlanar *planar, DXGI_FORMAT format, bool uav, UINT *plane)
{
   const bool narrow = planar->layout.element[0] == 1u;
   switch (format) {
   case DXGI_FORMAT_R8_UNORM:
   case DXGI_FORMAT_R8_UINT:
      *plane = 0u;
      return narrow;
   case DXGI_FORMAT_R8G8_UNORM:
   case DXGI_FORMAT_R8G8_UINT:
      *plane = 1u;
      return narrow;
   case DXGI_FORMAT_R16_UNORM:
   case DXGI_FORMAT_R16_UINT:
      *plane = 0u;
      return !narrow;
   case DXGI_FORMAT_R16G16_UNORM:
   case DXGI_FORMAT_R16G16_UINT:
      *plane = 1u;
      return !narrow;
   case DXGI_FORMAT_R32_UINT:
      *plane = 1u;
      return !narrow && uav;
   default:
      return false;
   }
}

D3D11DDI_DEVICEFUNCS inner; /* the table before the hook */
std::once_flag inner_once;

/* Render targets on the planes work through the frontend but are opt-in
 * until a bench run has shown them.  Programs cannot see that: the runtime
 * answers CheckFormatSupport for NV12 and P010 with SHADER_SAMPLE,
 * RENDER_TARGET and TYPED_UNORDERED_ACCESS_VIEW whatever the driver says
 * (measured with a driver that reports no bit at all); of the DDI's bits only
 * the decoder's, the encoder's and the video processor's reach a program. */
bool
planar_targets(void)
{
   return AgxD3d10WindowsDiagnosticSwitch("APPLE_AGX_D3D11_PLANAR_TARGET") != FALSE;
}

/* On by default; APPLE_AGX_D3D11_PLANAR_SHARED=0 refuses to create and to open
 * shared planar textures. */
bool
planar_sharing(void)
{
   return AgxD3d11SwitchOn("APPLE_AGX_D3D11_PLANAR_SHARED");
}

/* Presentable and mipmapped planar textures are not implemented, nor shared
 * arrays, nor shared sizes above the kernel driver's limit; a decoder needs a
 * decoder.  D3D11_BIND_VIDEO_ENCODER only announces that an encoder may read
 * the texture: Media Foundation sets it on the frames a software decoder
 * uploads. */
bool
planar_supported(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *args)
{
   const UINT binds = D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET |
                      D3D11_DDI_BIND_UNORDERED_ACCESS | D3D11_DDI_BIND_VIDEO_ENCODER;
   struct agx_video_planes layout;
   const bool shared = args->MiscFlags == D3D10_DDI_RESOURCE_MISC_SHARED;
   if (shared && (args->ArraySize != 1 || args->Usage != D3D10_DDI_USAGE_DEFAULT || args->MapFlags ||
                  !planar_sharing() || !args->pMipInfoList ||
                  !AgxD3d10WindowsPlanarShareable(CastDevice(hDevice)->windows, args->Format,
                                                  args->pMipInfoList[0].TexelWidth,
                                                  args->pMipInfoList[0].TexelHeight)))
      return false;
   return AgxD3d11PlanarEnabled() && args->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D &&
          args->pMipInfoList && args->MipLevels == 1 && args->ArraySize >= 1 &&
          args->SampleDesc.Count == 1 && args->SampleDesc.Quality == 0 &&
          (!args->MiscFlags || shared) && !args->pPrimaryDesc && !args->ByteStride &&
          !(args->BindFlags & ~binds) &&
          (!(args->BindFlags & D3D10_DDI_BIND_RENDER_TARGET) || planar_targets()) &&
          agx_video_plane_layout(planar_component(args->Format), args->pMipInfoList[0].TexelWidth,
                                 args->pMipInfoList[0].TexelHeight, &layout);
}

SIZE_T APIENTRY
CalcPrivateResourceSizePlanar(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *args)
{
   return args && planar_component(args->Format) ? sizeof(AgxPlanar) :
                                                   inner.pfnCalcPrivateResourceSize(hDevice, args);
}

void
planar_release(D3D10DDI_HDEVICE hDevice, AgxPlanar *planar)
{
   for (UINT p = 0; p < 2; ++p)
      if (planar->plane[p].resource)
         inner.pfnDestroyResource(hDevice, plane_handle(planar, p));
   if (planar->outer.presentation) {
      const HRESULT hr = AgxD3d10WindowsPresentationDestroy(CastDevice(hDevice)->windows,
                                                            &planar->outer.presentation);
      if (FAILED(hr))
         SetError(hDevice, hr);
   }
   for (UINT i = 0; planar->maps && i < planar->outer.NumSubResources; ++i)
      free(planar->maps[i].client);
   free(planar->maps);
   memset(planar, 0, sizeof(*planar));
}

/* The planes' formats, by the bytes of a luma texel. */
const DXGI_FORMAT plane_formats[2][2] = {{DXGI_FORMAT_R8_TYPELESS, DXGI_FORMAT_R8G8_TYPELESS},
                                         {DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16G16_TYPELESS}};

/* Makes the planes of `outer.presentation` two resources of the frontend. */
bool
planar_attach(D3D10DDI_HDEVICE hDevice, AgxPlanar *planar, DXGI_FORMAT format, UINT binds)
{
   Device *device = CastDevice(hDevice);
   struct pipe_resource *luma = AgxD3d10WindowsPlanarPlane(planar->outer.presentation, 0u);
   const UINT component = planar_component(format);
   ULONGLONG cookie = 0;
   ULONG generation = 0;
   planar->maps = static_cast<AgxPlanarMap *>(calloc(1, sizeof(AgxPlanarMap)));
   if (!planar->maps || !luma || !AgxD3d10WindowsIdentity(device->windows, &cookie, &generation) ||
       !agx_video_plane_layout(component, luma->width0, luma->height0, &planar->layout))
      return false;
   planar->outer.Format = format;
   planar->outer.usage = D3D10_DDI_USAGE_DEFAULT;
   planar->outer.bind_flags = binds;
   planar->outer.MipLevels = planar->outer.NumSubResources = 1;
   planar->outer.owner_device = device;
   for (UINT p = 0; p < 2; ++p) {
      Resource *plane = &planar->plane[p];
      /* DestroyResource reads them */
      plane->transfers = static_cast<struct pipe_transfer **>(calloc(1, sizeof(*plane->transfers)));
      if (!plane->transfers)
         return false;
      pipe_resource_reference(&plane->resource,
                              AgxD3d10WindowsPlanarPlane(planar->outer.presentation, p));
      plane->Format = plane_formats[component - 1u][p];
      plane->usage = D3D10_DDI_USAGE_DEFAULT;
      plane->bind_flags = (binds & ~(UINT)D3D11_DDI_BIND_VIDEO_ENCODER) | D3D10_DDI_BIND_SHADER_RESOURCE;
      plane->MipLevels = plane->NumSubResources = 1;
      plane->owner_device = device;
      plane->owner_cookie = cookie;
      plane->device_generation = generation;
   }
   planar->outer.agx_planar = planar;
   return true;
}

void APIENTRY UpdateSubresourcePlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT sub,
                             const D3D10_DDI_BOX *box, const VOID *data, UINT row, UINT depth);

void
create_shared_planar(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *args,
                     D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRTResource)
{
   AgxPlanar *planar = static_cast<AgxPlanar *>(hResource.pDrvPrivate);
   D3D11DDIARG_CREATERESOURCE storage = *args;
   storage.pInitialDataUP = NULL;
   HRESULT hr = AgxD3d10WindowsPlanarCreate(CastDevice(hDevice)->windows, &storage, hRTResource,
                                            &planar->outer.presentation);
   if (SUCCEEDED(hr) && !planar_attach(hDevice, planar, args->Format, args->BindFlags))
      hr = E_OUTOFMEMORY;
   UINT values[6] = {(UINT)args->Format, args->pMipInfoList[0].TexelWidth,
                     args->pMipInfoList[0].TexelHeight, args->BindFlags, args->pInitialDataUP != NULL,
                     (UINT)(ULONG_PTR)planar};
   if (FAILED(hr)) {
      AgxD3d10WindowsDiagnostic("reject-d3d11-planar-shared", hr, values, 6u);
      SetError(hDevice, hr);
      planar_release(hDevice, planar);
      return;
   }
   if (args->pInitialDataUP)
      UpdateSubresourcePlanar(hDevice, hResource, 0, NULL, args->pInitialDataUP[0].pSysMem,
                              args->pInitialDataUP[0].SysMemPitch, 0);
   static volatile LONG count;
   AgxD3d11Receipt(&count, "measure-d3d11-planar-shared", values, 6u);
}

SIZE_T APIENTRY
CalcPrivateOpenedResourceSizePlanar(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *args)
{
   return AgxD3d10WindowsPlanarOpened(args) != DXGI_FORMAT_UNKNOWN ?
      sizeof(AgxPlanar) : inner.pfnCalcPrivateOpenedResourceSize(hDevice, args);
}

void APIENTRY
OpenResourcePlanar(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *args,
                   D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRTResource)
{
   const DXGI_FORMAT format = AgxD3d10WindowsPlanarOpened(args);
   if (format == DXGI_FORMAT_UNKNOWN) {
      inner.pfnOpenResource(hDevice, args, hResource, hRTResource);
      return;
   }
   AgxPlanar *planar = static_cast<AgxPlanar *>(hResource.pDrvPrivate);
   memset(planar, 0, sizeof(*planar));
   HRESULT hr = E_NOTIMPL;
   if (AgxD3d11PlanarEnabled() && planar_sharing())
      hr = AgxD3d10WindowsPlanarOpen(CastDevice(hDevice)->windows, args, hRTResource,
                                     &planar->outer.presentation);
   /* The DDI does not repeat the creator's bind flags; the runtime, which
    * keeps them, admits the views. */
   if (SUCCEEDED(hr) && !planar_attach(hDevice, planar, format, D3D10_DDI_BIND_SHADER_RESOURCE |
                                       D3D10_DDI_BIND_RENDER_TARGET | D3D11_DDI_BIND_UNORDERED_ACCESS))
      hr = E_OUTOFMEMORY;
   if (FAILED(hr)) {
      /* the DDI's name: only under it does a refusal leave the device alive */
      refuse_from("OpenResource", hDevice, "reject-d3d11-planar-open", hr, (UINT)format,
                  args->NumAllocations);
      planar_release(hDevice, planar);
      return;
   }
   static volatile LONG count;
   UINT values[4] = {(UINT)format, planar->layout.width[0], planar->layout.height[0],
                     (UINT)(ULONG_PTR)planar};
   AgxD3d11Receipt(&count, "measure-d3d11-planar-opened", values, 4u);
}

void APIENTRY
CreateResourcePlanar(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *args,
                     D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRTResource)
{
   const UINT component = args ? planar_component(args->Format) : 0u;
   if (!component) {
      inner.pfnCreateResource(hDevice, args, hResource, hRTResource);
      return;
   }
   AgxPlanar *planar = static_cast<AgxPlanar *>(hResource.pDrvPrivate);
   memset(planar, 0, sizeof(*planar));
   if (!planar_supported(hDevice, args)) {
      UINT values[8] = {(UINT)args->Format, args->BindFlags, args->MiscFlags, (UINT)args->Usage,
                        args->MipLevels, args->ArraySize,
                        args->pMipInfoList ? args->pMipInfoList[0].TexelWidth : 0u,
                        args->pMipInfoList ? args->pMipInfoList[0].TexelHeight : 0u};
      AgxD3d10WindowsDiagnostic("reject-d3d11-planar", E_NOTIMPL, values, 8u);
      SetError(hDevice, E_NOTIMPL);
      return;
   }
   if (args->MiscFlags) {
      create_shared_planar(hDevice, args, hResource, hRTResource);
      return;
   }
   agx_video_plane_layout(component, args->pMipInfoList[0].TexelWidth,
                          args->pMipInfoList[0].TexelHeight, &planar->layout);
   planar->outer.Format = args->Format;
   planar->outer.MipLevels = 1;
   planar->outer.NumSubResources = args->ArraySize;
   planar->outer.usage = args->Usage;
   planar->outer.bind_flags = args->BindFlags;
   planar->outer.cpu_access = args->MapFlags;
   planar->outer.owner_device = CastDevice(hDevice);
   planar->maps = static_cast<AgxPlanarMap *>(calloc(args->ArraySize, sizeof(AgxPlanarMap)));
   D3D10_DDIARG_SUBRESOURCE_UP *initial = args->pInitialDataUP ?
      static_cast<D3D10_DDIARG_SUBRESOURCE_UP *>(calloc(args->ArraySize, sizeof(*initial))) : NULL;
   bool created = planar->maps && (!args->pInitialDataUP || initial);
   if (!created)
      SetError(hDevice, E_OUTOFMEMORY);
   for (UINT p = 0; created && p < 2; ++p) {
      D3D11DDIARG_CREATERESOURCE plane = *args;
      D3D10DDI_MIPINFO mip = args->pMipInfoList[0];
      mip.TexelWidth = mip.PhysicalWidth = planar->layout.width[p];
      mip.TexelHeight = mip.PhysicalHeight = planar->layout.height[p];
      plane.pMipInfoList = &mip;
      plane.Format = plane_formats[component - 1u][p];
      plane.BindFlags &= ~(UINT)D3D11_DDI_BIND_VIDEO_ENCODER;
      /* the video processor samples textures created without bind flags */
      if (args->Usage == D3D10_DDI_USAGE_DEFAULT)
         plane.BindFlags |= D3D10_DDI_BIND_SHADER_RESOURCE;
      for (UINT i = 0; initial && i < args->ArraySize; ++i) {
         initial[i] = args->pInitialDataUP[i];
         initial[i].pSysMem = static_cast<uint8_t *>(initial[i].pSysMem) +
            agx_video_plane_offset(p, initial[i].SysMemPitch, planar->layout.height[0]);
      }
      plane.pInitialDataUP = initial;
      /* the frontend reports its own error */
      inner.pfnCreateResource(hDevice, &plane, plane_handle(planar, p), hRTResource);
      created = planar->plane[p].resource != NULL;
   }
   free(initial);
   if (!created) {
      planar_release(hDevice, planar);
      return;
   }
   planar->outer.agx_planar = planar;
   static volatile LONG count;
   UINT values[6] = {(UINT)args->Format, planar->layout.width[0], planar->layout.height[0],
                     args->BindFlags, (UINT)args->Usage | (args->MapFlags << 8), args->ArraySize};
   AgxD3d11Receipt(&count, "measure-d3d11-planar-create", values, 6u);
}

void APIENTRY
DestroyResourcePlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
   AgxPlanar *planar = planar_from(hResource);
   if (planar)
      planar_release(hDevice, planar);
   else
      inner.pfnDestroyResource(hDevice, hResource);
}

/* Copies between the planes' maps and the client's one block of rows. */
void
planar_transfer(const AgxPlanar *planar, const AgxPlanarMap *map, bool to_client)
{
   for (UINT p = 0; p < 2; ++p) {
      uint8_t *client = map->client + agx_video_plane_offset(p, map->pitch, planar->layout.height[0]);
      const size_t row = (size_t)planar->layout.width[p] * planar->layout.element[p];
      for (UINT y = 0; y < planar->layout.height[p]; ++y) {
         uint8_t *c = client + (size_t)y * map->pitch;
         uint8_t *s = map->plane[p] + (size_t)y * map->plane_pitch[p];
         memcpy(to_client ? c : s, to_client ? s : c, row);
      }
   }
}

template <PFND3D10DDI_RESOURCEMAP D3D11DDI_DEVICEFUNCS::*entry>
void APIENTRY
MapPlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT sub, D3D10_DDI_MAP type,
          UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *out)
{
   AgxPlanar *planar = planar_from(hResource);
   if (!planar) {
      (inner.*entry)(hDevice, hResource, sub, type, flags, out);
      return;
   }
   if (!out || sub >= planar->outer.NumSubResources || planar->maps[sub].mapped) {
      refuse(hDevice, "reject-d3d11-planar-map", E_INVALIDARG, sub, (UINT)type);
      return;
   }
   out->pData = NULL;
   out->RowPitch = out->DepthPitch = 0;
   AgxPlanarMap *map = &planar->maps[sub];
   if (!map->client) {
      map->pitch = ((size_t)planar->layout.width[0] * planar->layout.element[0] + 255u) & ~(size_t)255u;
      map->bytes = map->pitch * (planar->layout.height[0] + planar->layout.height[1]);
      map->client = static_cast<uint8_t *>(malloc(map->bytes));
      if (!map->client) {
         refuse(hDevice, "reject-d3d11-planar-map", E_OUTOFMEMORY, sub, (UINT)map->bytes);
         return;
      }
   }
   for (UINT p = 0; p < 2; ++p) {
      D3D10DDI_MAPPED_SUBRESOURCE plane = {};
      (inner.*entry)(hDevice, plane_handle(planar, p), sub, type, flags, &plane);
      if (!plane.pData) {
         /* the frontend reported its error (DONOTWAIT: still drawing) */
         if (p)
            inner.pfnResourceUnmap(hDevice, plane_handle(planar, 0), sub);
         return;
      }
      map->plane[p] = static_cast<uint8_t *>(plane.pData);
      map->plane_pitch[p] = plane.RowPitch;
   }
   map->mapped = true;
   map->write = type != D3D10_DDI_MAP_READ;
   /* A write map keeps the texels the application does not write; a discard
    * map promises nothing. The client copy of a texture without views stays
    * valid until a copy or an update writes it, so a staging upload loop
    * gathers once. */
   if (!map->current && type != D3D10_DDI_MAP_WRITE_DISCARD)
      planar_transfer(planar, map, true);
   map->current = !planar->outer.bind_flags;
   out->pData = map->client;
   out->RowPitch = (UINT)map->pitch;
   out->DepthPitch = (UINT)map->bytes;
}

template <PFND3D10DDI_RESOURCEUNMAP D3D11DDI_DEVICEFUNCS::*entry>
void APIENTRY
UnmapPlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT sub)
{
   AgxPlanar *planar = planar_from(hResource);
   if (!planar) {
      (inner.*entry)(hDevice, hResource, sub);
      return;
   }
   if (sub >= planar->outer.NumSubResources || !planar->maps[sub].mapped) {
      refuse(hDevice, "reject-d3d11-planar-map", E_INVALIDARG, sub, ~0u);
      return;
   }
   AgxPlanarMap *map = &planar->maps[sub];
   if (map->write)
      planar_transfer(planar, map, false);
   for (UINT p = 0; p < 2; ++p)
      (inner.*entry)(hDevice, plane_handle(planar, p), sub);
   map->mapped = false;
}

BOOL APIENTRY
ResourceIsStagingBusyPlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
   AgxPlanar *planar = planar_from(hResource);
   if (!planar)
      return inner.pfnResourceIsStagingBusy(hDevice, hResource);
   return inner.pfnResourceIsStagingBusy(hDevice, plane_handle(planar, 0)) ||
          inner.pfnResourceIsStagingBusy(hDevice, plane_handle(planar, 1));
}

/* The subresource's planes change: its client copy is stale. */
void
planar_written(AgxPlanar *planar, UINT sub)
{
   for (UINT i = 0; i < planar->outer.NumSubResources; ++i)
      if (sub == ~0u || i == sub)
         planar->maps[i].current = false;
}

template <PFND3D10DDI_RESOURCECOPY D3D11DDI_DEVICEFUNCS::*entry>
void APIENTRY
CopyPlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
   if (!planar_from(hDst) && !planar_from(hSrc)) {
      (inner.*entry)(hDevice, hDst, hSrc);
      return;
   }
   for (UINT p = 0; p < 2; ++p) {
      AgxPlanarCopy plane;
      if (!AgxD3d11PlanarCopy(p, hDst, 0, 0, hSrc, NULL, &plane)) {
         refuse(hDevice, "reject-d3d11-planar-copy", E_NOTIMPL, planar_from(hDst) != NULL,
                planar_from(hSrc) != NULL);
         return;
      }
      (inner.*entry)(hDevice, plane.dst, plane.src);
   }
   planar_written(planar_from(hDst), ~0u);
}

template <PFND3D10DDI_RESOURCECOPYREGION D3D11DDI_DEVICEFUNCS::*entry>
void APIENTRY
CopyRegionPlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT dstSub, UINT x, UINT y,
                 UINT z, D3D10DDI_HRESOURCE hSrc, UINT srcSub, const D3D10_DDI_BOX *box)
{
   if (!planar_from(hDst) && !planar_from(hSrc)) {
      (inner.*entry)(hDevice, hDst, dstSub, x, y, z, hSrc, srcSub, box);
      return;
   }
   for (UINT p = 0; p < 2; ++p) {
      AgxPlanarCopy plane;
      if (!AgxD3d11PlanarCopy(p, hDst, x, y, hSrc, box, &plane)) {
         refuse(hDevice, "reject-d3d11-planar-copy", E_NOTIMPL, x, y);
         return;
      }
      (inner.*entry)(hDevice, plane.dst, dstSub, plane.x, plane.y, z, plane.src, srcSub, plane.box);
   }
}

void APIENTRY
UpdateSubresourcePlanar(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, UINT sub,
                        const D3D10_DDI_BOX *box, const VOID *data, UINT row, UINT depth)
{
   AgxPlanar *planar = planar_from(hDst);
   if (!planar) {
      inner.pfnResourceUpdateSubresourceUP(hDevice, hDst, sub, box, data, row, depth);
      return;
   }
   const UINT height = box ? (UINT)(box->bottom - box->top) : planar->layout.height[0];
   for (UINT p = 0; p < 2; ++p) {
      D3D10_DDI_BOX plane = {};
      if (box) {
         if (box->right <= box->left || box->bottom <= box->top || box->back <= box->front)
            return;
         const unsigned luma[4] = {(unsigned)box->left, (unsigned)box->top, (unsigned)box->right,
                                   (unsigned)box->bottom};
         unsigned part[4];
         if (!agx_video_plane_box(p, luma, part)) {
            refuse(hDevice, "reject-d3d11-planar-update", E_INVALIDARG, luma[0], luma[1]);
            return;
         }
         plane = *box;
         plane.left = part[0];
         plane.top = part[1];
         plane.right = part[2];
         plane.bottom = part[3];
      }
      inner.pfnResourceUpdateSubresourceUP(hDevice, plane_handle(planar, p), sub, box ? &plane : NULL,
         static_cast<const uint8_t *>(data) + agx_video_plane_offset(p, row, height), row, depth);
   }
   planar_written(planar, sub);
}

/* A view of a planar resource is a view of the plane its format names;
 * `args` is the runtime's or a copy naming that plane. `create` is the
 * entry's name: only a refusal under a Create name leaves the device alive
 * (AgxCreateRefusal). */
template <typename Args>
bool
planar_view(const char *create, D3D10DDI_HDEVICE hDevice, const Args *&args, bool uav, Args *copy)
{
   AgxPlanar *planar = args ? planar_from(args->hDrvResource) : NULL;
   if (!planar)
      return true;
   UINT plane = 0;
   if (!planar_view_plane(planar, args->Format, uav, &plane)) {
      refuse_from(create, hDevice, "reject-d3d11-planar-view", E_INVALIDARG,
                  (UINT)planar->outer.Format, (UINT)args->Format);
      return false;
   }
   *copy = *args;
   copy->hDrvResource = plane_handle(planar, plane);
   args = copy;
   return true;
}

void APIENTRY
CreateShaderResourceViewPlanar(D3D10DDI_HDEVICE hDevice,
                               const D3D11DDIARG_CREATESHADERRESOURCEVIEW *args,
                               D3D10DDI_HSHADERRESOURCEVIEW hView,
                               D3D10DDI_HRTSHADERRESOURCEVIEW hRTView)
{
   D3D11DDIARG_CREATESHADERRESOURCEVIEW copy;
   if (planar_view(__func__, hDevice, args, false, &copy))
      inner.pfnCreateShaderResourceView(hDevice, args, hView, hRTView);
}

void APIENTRY
CreateRenderTargetViewPlanar(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATERENDERTARGETVIEW *args,
                             D3D10DDI_HRENDERTARGETVIEW hView, D3D10DDI_HRTRENDERTARGETVIEW hRTView)
{
   D3D10DDIARG_CREATERENDERTARGETVIEW copy;
   if (planar_view(__func__, hDevice, args, false, &copy))
      inner.pfnCreateRenderTargetView(hDevice, args, hView, hRTView);
}

void APIENTRY
CreateUnorderedAccessViewPlanar(D3D10DDI_HDEVICE hDevice,
                                const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *args,
                                D3D11DDI_HUNORDEREDACCESSVIEW hView,
                                D3D11DDI_HRTUNORDEREDACCESSVIEW hRTView)
{
   D3D11DDIARG_CREATEUNORDEREDACCESSVIEW copy;
   if (planar_view(__func__, hDevice, args, true, &copy))
      inner.pfnCreateUnorderedAccessView(hDevice, args, hView, hRTView);
}

void APIENTRY
CheckFormatSupportPlanar(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT format, UINT *caps)
{
   inner.pfnCheckFormatSupport(hDevice, format, caps);
   if (planar_component(format) && AgxD3d11PlanarEnabled())
      /* what the two planes' formats do, through their views */
      *caps = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES |
              (planar_targets() ? D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET : 0u);
   *caps |= AgxD3d11VideoFormatSupport(format);
}

} /* namespace */

bool
AgxD3d11PlanarEnabled(void)
{
   return AgxD3d11SwitchOn("APPLE_AGX_D3D11_PLANAR");
}

bool
AgxD3d11PlanarResource(D3D10DDI_HRESOURCE resource)
{
   return planar_from(resource) != NULL;
}

bool
AgxD3d11PlanarSlice(D3D10DDI_HRESOURCE resource, DXGI_FORMAT view, UINT slice)
{
   const AgxPlanar *planar = planar_from(resource);
   UINT plane = 0;
   /* the view entry itself refuses R32_UINT for anything but a UAV */
   return planar && planar_view_plane(planar, view, true, &plane) && slice == plane;
}

bool
AgxD3d11PlanarCopy(UINT plane, D3D10DDI_HRESOURCE hDst, UINT x, UINT y, D3D10DDI_HRESOURCE hSrc,
                   const D3D10_DDI_BOX *box, AgxPlanarCopy *out)
{
   AgxPlanar *dst = planar_from(hDst), *src = planar_from(hSrc);
   if (!dst || !src || dst->outer.Format != src->outer.Format || (x & 1u) || (y & 1u))
      return false;
   out->dst = plane_handle(dst, plane);
   out->src = plane_handle(src, plane);
   out->x = plane ? x / 2u : x;
   out->y = plane ? y / 2u : y;
   out->box = NULL;
   if (box) {
      const unsigned luma[4] = {(unsigned)box->left, (unsigned)box->top, (unsigned)box->right,
                                (unsigned)box->bottom};
      unsigned part[4];
      if (!agx_video_plane_box(plane, luma, part))
         return false;
      out->storage = *box;
      out->storage.left = part[0];
      out->storage.top = part[1];
      out->storage.right = part[2];
      out->storage.bottom = part[3];
      out->box = &out->storage;
   }
   planar_written(dst, ~0u);
   return true;
}

void
AgxD3d11PlanarHook(D3D11DDI_DEVICEFUNCS *f)
{
   std::call_once(inner_once, [f]() { inner = *f; });
   f->pfnCheckFormatSupport = CheckFormatSupportPlanar;
   f->pfnCalcPrivateResourceSize = CalcPrivateResourceSizePlanar;
   f->pfnCreateResource = CreateResourcePlanar;
   f->pfnCalcPrivateOpenedResourceSize = CalcPrivateOpenedResourceSizePlanar;
   f->pfnOpenResource = OpenResourcePlanar;
   f->pfnDestroyResource = DestroyResourcePlanar;
   f->pfnResourceMap = MapPlanar<&D3D11DDI_DEVICEFUNCS::pfnResourceMap>;
   f->pfnResourceUnmap = UnmapPlanar<&D3D11DDI_DEVICEFUNCS::pfnResourceUnmap>;
   f->pfnStagingResourceMap = MapPlanar<&D3D11DDI_DEVICEFUNCS::pfnStagingResourceMap>;
   f->pfnStagingResourceUnmap = UnmapPlanar<&D3D11DDI_DEVICEFUNCS::pfnStagingResourceUnmap>;
   f->pfnDynamicResourceMapDiscard = MapPlanar<&D3D11DDI_DEVICEFUNCS::pfnDynamicResourceMapDiscard>;
   f->pfnDynamicResourceUnmap = UnmapPlanar<&D3D11DDI_DEVICEFUNCS::pfnDynamicResourceUnmap>;
   f->pfnResourceIsStagingBusy = ResourceIsStagingBusyPlanar;
   f->pfnResourceCopy = CopyPlanar<&D3D11DDI_DEVICEFUNCS::pfnResourceCopy>;
   f->pfnResourceConvert = CopyPlanar<&D3D11DDI_DEVICEFUNCS::pfnResourceConvert>;
   f->pfnResourceCopyRegion = CopyRegionPlanar<&D3D11DDI_DEVICEFUNCS::pfnResourceCopyRegion>;
   f->pfnResourceConvertRegion = CopyRegionPlanar<&D3D11DDI_DEVICEFUNCS::pfnResourceConvertRegion>;
   f->pfnResourceUpdateSubresourceUP = UpdateSubresourcePlanar;
   f->pfnCreateShaderResourceView = CreateShaderResourceViewPlanar;
   f->pfnCreateRenderTargetView = CreateRenderTargetViewPlanar;
   f->pfnCreateUnorderedAccessView = CreateUnorderedAccessViewPlanar;
}

