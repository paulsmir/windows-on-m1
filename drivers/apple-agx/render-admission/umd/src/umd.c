#include <windows.h>
#include <wingdi.h>
#include <signal.h>
#pragma warning(push)
#pragma warning(disable : 4201)
#include <dbghelp.h>
#pragma warning(pop)

/* d3d10umddi.h includes d3dkmddi.h, which expects this kernel-style type. */
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;

#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#pragma warning(pop)

#include "direct_flip_contract.h"
#include "umd_cxx_throw_info.h"
#include "umd_internal.h"

#if defined(APPLE_AGX_UMD_NATIVE_FRONTEND)
HRESULT APIENTRY MesaD3d10OpenAdapter10_2(
    D3D10DDIARG_OPENADAPTER *OpenAdapter);
#endif

#if defined(APPLE_AGX_UMD_ADMISSION_TRACE)
#define ADMISSION_UMD_TRACE(Text)                                             \
  OutputDebugStringW(L"AppleAgxUMD: " Text L"\n")
#else
#define ADMISSION_UMD_TRACE(Text) ((void)0)
#endif


static SIZE_T APIENTRY AdmissionUmdCalcPrivateDeviceSize(
    D3D10DDI_HADAPTER Adapter,
    const D3D10DDIARG_CALCPRIVATEDEVICESIZE *Args);
static HRESULT APIENTRY AdmissionUmdCreateDevice(
    D3D10DDI_HADAPTER Adapter, D3D10DDIARG_CREATEDEVICE *Args);
static HRESULT APIENTRY AdmissionUmdCloseAdapter(D3D10DDI_HADAPTER Adapter);
static HRESULT APIENTRY AdmissionUmdGetSupportedVersions(
    D3D10DDI_HADAPTER Adapter, UINT32 *Entries, UINT64 *Versions);
static HRESULT APIENTRY AdmissionUmdGetCaps(
    D3D10DDI_HADAPTER Adapter, const D3D10_2DDIARG_GETCAPS *Caps);
static SIZE_T APIENTRY AdmissionUmdCalcPrivateResourceSize(
    D3D10DDI_HDEVICE Device,
    const D3D11DDIARG_CREATERESOURCE *CreateResource);
static SIZE_T APIENTRY AdmissionUmdCalcPrivateOpenedResourceSize(
    D3D10DDI_HDEVICE Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource);
VOID APIENTRY AdmissionUmdCreateResource(
    D3D10DDI_HDEVICE Device,
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRESOURCE Resource, D3D10DDI_HRTRESOURCE RuntimeResource);
VOID APIENTRY AdmissionUmdOpenResource(
    D3D10DDI_HDEVICE Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRESOURCE Resource, D3D10DDI_HRTRESOURCE RuntimeResource);
VOID APIENTRY AdmissionUmdDestroyResource(
    D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE Resource);
static VOID APIENTRY AdmissionUmdCheckFormatSupport(
    D3D10DDI_HDEVICE Device, DXGI_FORMAT Format, UINT *FormatSupport);
static BOOL APIENTRY AdmissionUmdFlush(D3D10DDI_HDEVICE Device,
                                       UINT FlushFlags);
static VOID APIENTRY AdmissionUmdDestroyDevice(D3D10DDI_HDEVICE Device);
static VOID APIENTRY AdmissionUmdCheckDirectFlipSupport(
    D3D10DDI_HDEVICE Device, D3D10DDI_HRESOURCE CurrentResource,
    D3D10DDI_HRESOURCE CandidateResource, UINT Flags, BOOL *Supported);
static HRESULT APIENTRY AdmissionUmdPresent(DXGI_DDI_ARG_PRESENT *Args);
static HRESULT APIENTRY AdmissionUmdPresent1(DXGI_DDI_ARG_PRESENT1 *Args);
HRESULT APIENTRY AdmissionUmdSetDisplayMode(
    DXGI_DDI_ARG_SETDISPLAYMODE *Args);
static HRESULT APIENTRY AdmissionUmdRotateResourceIdentities(
    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *Args);

static ADMISSION_UMD_ADAPTER *AdmissionUmdAdapterFromHandle(
    D3D10DDI_HADAPTER Handle) {
  ADMISSION_UMD_ADAPTER *adapter =
      (ADMISSION_UMD_ADAPTER *)Handle.pDrvPrivate;
  return adapter != NULL && adapter->Magic == ADMISSION_UMD_ADAPTER_MAGIC
             ? adapter
             : NULL;
}

static ADMISSION_UMD_DEVICE *AdmissionUmdDeviceFromHandle(
    D3D10DDI_HDEVICE Handle) {
  ADMISSION_UMD_DEVICE *device =
      (ADMISSION_UMD_DEVICE *)Handle.pDrvPrivate;
  return device != NULL && device->Magic == ADMISSION_UMD_DEVICE_MAGIC
             ? device
             : NULL;
}

static ADMISSION_UMD_DEVICE *AdmissionUmdDeviceFromDxgi(
    DXGI_DDI_HDEVICE Handle) {
  ADMISSION_UMD_DEVICE *device =
      (ADMISSION_UMD_DEVICE *)(UINT_PTR)Handle;
  return device != NULL && device->Magic == ADMISSION_UMD_DEVICE_MAGIC
             ? device
             : NULL;
}

static ADMISSION_UMD_RESOURCE *AdmissionUmdResourceFromHandle(
    D3D10DDI_HRESOURCE Handle) {
  ADMISSION_UMD_RESOURCE *resource =
      (ADMISSION_UMD_RESOURCE *)Handle.pDrvPrivate;
  return resource != NULL && resource->Magic == ADMISSION_UMD_RESOURCE_MAGIC
             ? resource
             : NULL;
}

static ADMISSION_UMD_RESOURCE *AdmissionUmdResourceFromDxgi(
    DXGI_DDI_HRESOURCE Handle) {
  ADMISSION_UMD_RESOURCE *resource =
      (ADMISSION_UMD_RESOURCE *)(UINT_PTR)Handle;
  return resource != NULL && resource->Magic == ADMISSION_UMD_RESOURCE_MAGIC
             ? resource
             : NULL;
}




/* BP-1: umd_primary_backbuffer.h names A8R8G8B8 storage without d3dukmdt.h. */
C_ASSERT(ADMISSION_UMD_STORAGE_A8R8G8B8 == (UINT)D3DDDIFMT_A8R8G8B8);
/* PL-1c: superseded primaries are chained through their first field
 * (umd_primary_retention.h ADMISSION_UMD_RETENTION_LINK). */
C_ASSERT(FIELD_OFFSET(ADMISSION_UMD_RETIREMENT, Next) == 0);

/* The storage AdmissionUmdDescribePrimary gives each shared DXGI format, and
 * the pairs of the KMD's GDI textures (AdmissionGdiSurfaceResource): DXGI has
 * no format of its own for X8B8G8R8. */
static BOOLEAN AdmissionUmdSharedFormatStorage(UINT DxgiFormat,
                                               UINT StorageFormat) {
  switch (DxgiFormat) {
  case DXGI_FORMAT_B8G8R8A8_UNORM:
  case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    return StorageFormat == (UINT)D3DDDIFMT_A8R8G8B8;
  case DXGI_FORMAT_B8G8R8X8_UNORM:
    return StorageFormat == (UINT)D3DDDIFMT_X8R8G8B8;
  case DXGI_FORMAT_R8G8B8A8_UNORM:
    return StorageFormat == (UINT)D3DDDIFMT_A8B8G8R8 ||
           StorageFormat == (UINT)D3DDDIFMT_X8B8G8R8;
  case DXGI_FORMAT_A8_UNORM:
    return StorageFormat == (UINT)D3DDDIFMT_A8B8G8R8;
  default:
    return FALSE;
  }
}

/* A D3D10/11 swap-chain buffer in RGBA8 may be a primary (pPrimaryDesc).
 * APPLE_AGX_D3D_RGBA_PRIMARY=0 in the application's environment refuses it, as
 * before; read once per process, only when such a resource is created. */
static BOOLEAN AdmissionUmdRgbaPrimaryEnabled(void) {
  static volatile LONG cached = -1;
  LONG value = InterlockedCompareExchange(&cached, -1, -1);
  if (value < 0) {
    WCHAR option[2];
    value = GetEnvironmentVariableW(L"APPLE_AGX_D3D_RGBA_PRIMARY", option,
                                    2u) == 1u && option[0] == L'0' ? 0 : 1;
    InterlockedExchange(&cached, value);
  }
  return value != 0 ? TRUE : FALSE;
}

static BOOLEAN AdmissionUmdDescribePrimary(
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    ADMISSION_UMD_DIRECT_FLIP_RESOURCE *Description) {
  /* Discard-on-present relaxes content preservation. The displayable marker
   * uses the existing linear BGRA allocation contract; it must not turn the
   * non-displayable RGBA path into a scanout resource. EXP1038: without the
   * WDDM 3.0 DisplayableSupport cap DXGI marks RGBA8 flip-model buffers
   * displayable too (WinUI); they keep the non-scanout RGBA allocation
   * (Displayable 0, never direct-flip compatible) instead of failing.
   * EXP3279: with DirectFlip/MPO reported the same buffer also carries
   * pPrimaryDesc. It is the allocation the D3D12 runtime's RGBA8 PRIMARY
   * back buffers have had since BP-1: a kernel primary, Displayable 0 here,
   * and the KMD scans an allocation out only in its own format
   * (AdmissionScanoutFormatCode) and only when the broker offers it. */
  const UINT allowedMiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED |
      D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT |
      D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
  if (CreateResource == NULL || Description == NULL ||
      CreateResource->pMipInfoList == NULL ||
      CreateResource->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
      (CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
       CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
       CreateResource->Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
       CreateResource->Format != DXGI_FORMAT_A8_UNORM) ||
      (CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
       CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
       CreateResource->pPrimaryDesc != NULL &&
       (CreateResource->Format != DXGI_FORMAT_R8G8B8A8_UNORM ||
        !AdmissionUmdRgbaPrimaryEnabled())) ||
      !CreateResource->pMipInfoList[0].TexelWidth ||
      !CreateResource->pMipInfoList[0].TexelHeight ||
      CreateResource->pMipInfoList[0].TexelWidth > ADMISSION_PRESENTATION_MAX_EXTENT ||
      CreateResource->pMipInfoList[0].TexelHeight > ADMISSION_PRESENTATION_MAX_EXTENT ||
      CreateResource->pMipInfoList[0].TexelDepth != 1u ||
      /* WP-1 (EXP2362/EXP2363): the rc106 "a primary must be an offered
       * fixed-panel mode" test no longer sits here.  With DirectFlip/MPO
       * reported DXGI creates every flip-model back buffer as a displayable
       * primary of the WINDOW's size (CS 1.6: 640x480); refusing it removed
       * the application's device.  A primary is accepted at any size the
       * allocator supports; the mode-equal geometry is required where an
       * allocation becomes the full-screen scan-out: SetDisplayMode
       * (AdmissionUmdResourceIsExact) in user mode, and the flip /
       * SetVidPnSourceAddress / Set3 plane-0 paths in the KMD. */
      CreateResource->Usage != D3D10_DDI_USAGE_DEFAULT || CreateResource->MapFlags ||
      (CreateResource->MiscFlags & ~allowedMiscFlags) ||
      ((CreateResource->MiscFlags &
        D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE) != 0u &&
       CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
       CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB &&
       (CreateResource->Format != DXGI_FORMAT_R8G8B8A8_UNORM ||
        (CreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) == 0u)) ||
      ((CreateResource->MiscFlags &
        D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT) != 0u &&
       (CreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) == 0u) ||
      (CreateResource->BindFlags & ~(D3D10_DDI_BIND_RENDER_TARGET |
          D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_PRESENT)) ||
      CreateResource->MipLevels != 1u || CreateResource->ArraySize != 1u ||
      CreateResource->SampleDesc.Count != 1u ||
      CreateResource->SampleDesc.Quality != 0u ||
      /* A shared texture with any RT/SRV binds is the same linear
       * allocation; EXP1226: opengl32's window redirection surface is
       * SRV-only (the GL ICD writes it, DWM samples it). EXP1327: D3D11.1
       * shares R8G8B8A8 Texture2Ds (guaranteed) and A8_UNORM ones
       * (ExtendedResourceSharing, derived from the DDI version; the FL 11_0
       * desktop's composition masks); the frontend stores A8_UNORM as
       * RGBA8 (AgxD3d10LoweredTextureFormat), so both share the RGBA8
       * allocation. */
      ((CreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) == 0u &&
       (CreateResource->MiscFlags != D3D10_DDI_RESOURCE_MISC_SHARED ||
        (CreateResource->Format != DXGI_FORMAT_B8G8R8A8_UNORM &&
         CreateResource->Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         CreateResource->Format != DXGI_FORMAT_A8_UNORM) ||
        (CreateResource->BindFlags & (D3D10_DDI_BIND_RENDER_TARGET |
                                      D3D10_DDI_BIND_SHADER_RESOURCE)) == 0u)) ||
      CreateResource->pInitialDataUP != NULL)
    return FALSE;
  ZeroMemory(Description, sizeof(*Description));
  Description->Magic = ADMISSION_UMD_DIRECT_FLIP_RESOURCE_MAGIC;
  Description->Version = ADMISSION_UMD_DIRECT_FLIP_RESOURCE_VERSION;
  if (!AdmissionAllocationDescribe(
          CreateResource->pMipInfoList[0].TexelWidth,
          CreateResource->pMipInfoList[0].TexelHeight,
          4u, (UINT)D3DKMDT_GDISURFACE_TEXTURE,
          CreateResource->Format == DXGI_FORMAT_R8G8B8A8_UNORM ||
          CreateResource->Format == DXGI_FORMAT_A8_UNORM
              ? (UINT)D3DDDIFMT_A8B8G8R8 : (UINT)D3DDDIFMT_A8R8G8B8,
          0u, &Description->Allocation))
    return FALSE;
  /* AIL linear layers are cache-line padded; no layout metadata is implicit. */
  Description->Allocation.Size = (Description->Allocation.Size + 127ULL) & ~127ULL;
  Description->SegmentId = 2u;
  Description->Linear = 1u;
  Description->Displayable =
      (CreateResource->Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
       CreateResource->Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ? 1u : 0u;
  return TRUE;
}

/* A shared NV12, P010 or P016 texture (umd_planar_share.h). Its two planes
 * and their bindings are the D3D11 frontend's matter (agx_d3d11_planar.cpp). */
static BOOLEAN AdmissionUmdDescribePlanar(
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    ADMISSION_UMD_DIRECT_FLIP_RESOURCE *Description) {
  if (CreateResource->pMipInfoList == NULL ||
      CreateResource->ResourceDimension != D3D10DDIRESOURCE_TEXTURE2D ||
      CreateResource->MiscFlags != D3D10_DDI_RESOURCE_MISC_SHARED ||
      CreateResource->Usage != D3D10_DDI_USAGE_DEFAULT ||
      CreateResource->MapFlags != 0u || CreateResource->MipLevels != 1u ||
      CreateResource->ArraySize != 1u ||
      CreateResource->SampleDesc.Count != 1u ||
      CreateResource->SampleDesc.Quality != 0u ||
      (CreateResource->BindFlags & D3D10_DDI_BIND_PRESENT) != 0u ||
      CreateResource->pPrimaryDesc != NULL ||
      CreateResource->pInitialDataUP != NULL)
    return FALSE;
  ZeroMemory(Description, sizeof(*Description));
  Description->Magic = ADMISSION_UMD_DIRECT_FLIP_RESOURCE_MAGIC;
  Description->Version = ADMISSION_UMD_DIRECT_FLIP_RESOURCE_VERSION;
  Description->SegmentId = 2u;
  Description->Linear = 1u;
  return AdmissionUmdPlanarDescribe((UINT)CreateResource->Format,
                                    CreateResource->pMipInfoList[0].TexelWidth,
                                    CreateResource->pMipInfoList[0].TexelHeight,
                                    &Description->Allocation)
             ? TRUE
             : FALSE;
}

static BOOLEAN AdmissionUmdDescribeShared(
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    ADMISSION_UMD_DIRECT_FLIP_RESOURCE *Description) {
  UINT fourCc;
  return CreateResource != NULL &&
                 AdmissionUmdPlanarStorage((UINT)CreateResource->Format, &fourCc) != 0u
             ? AdmissionUmdDescribePlanar(CreateResource, Description)
             : AdmissionUmdDescribePrimary(CreateResource, Description);
}

/* The storage formats an opener takes, for the format the creator names. */
static BOOLEAN AdmissionUmdOpenedStorage(
    const ADMISSION_PRESENT_RESOURCE_DATA *ResourceData,
    const ADMISSION_ALLOCATION_DESCRIPTION *Description) {
  UINT fourCc;
  if (ResourceData != NULL &&
      AdmissionUmdPlanarStorage(ResourceData->Format, &fourCc) != 0u)
    return AdmissionUmdPlanarDescribed(ResourceData->Format, Description)
               ? TRUE : FALSE;
  return (Description->Format == (UINT)D3DDDIFMT_A8R8G8B8 ||
          Description->Format == (UINT)D3DDDIFMT_A8B8G8R8 ||
          /* only a GDI texture names its DXGI_FORMAT for an X8 storage */
          (ResourceData != NULL &&
           (ResourceData->Flags & ADMISSION_PRESENT_RESOURCE_GDI) != 0u &&
           (Description->Format == (UINT)D3DDDIFMT_X8R8G8B8 ||
            Description->Format == (UINT)D3DDDIFMT_X8B8G8R8))) &&
                 Description->BytesPerPixel == 4u &&
                 (ResourceData == NULL || ResourceData->Format == 0u ||
                  AdmissionUmdSharedFormatStorage(ResourceData->Format,
                                                  Description->Format))
             ? TRUE
             : FALSE;
}

/* Where the KMD places a presentation allocation (ADMISSION_PRESENT_RESOURCE_
 * POOL). Direct flip and identity rotation admit segment 2 only
 * (direct_flip_contract.c), so a pool surface answers "no" there; a blt
 * present and a shared open take either. */
static UINT AdmissionUmdPresentationSegment(UINT ResourceDataFlags) {
  return (ResourceDataFlags & ADMISSION_PRESENT_RESOURCE_POOL) != 0u ? 3u : 2u;
}

static BOOLEAN AdmissionUmdResourceIsExact(
    const ADMISSION_UMD_RESOURCE *Resource) {
  return Resource != NULL && Resource->KernelAllocation != 0u &&
                 AdmissionUmdDirectFlipCompatible(
                     &Resource->DirectFlip, &Resource->DirectFlip, 0u,
                     (UINT)D3DDDIFMT_A8R8G8B8)
             ? TRUE
             : FALSE;
}

/* Backbuffers may require DXGI conversion; scanout eligibility stays separate. */
static BOOLEAN AdmissionUmdResourceIsPresentable(
    const ADMISSION_UMD_RESOURCE *Resource) {
  const ADMISSION_UMD_DIRECT_FLIP_RESOURCE *r;
  const ADMISSION_ALLOCATION_DESCRIPTION *a;
  if (Resource == NULL || Resource->Magic != ADMISSION_UMD_RESOURCE_MAGIC ||
      Resource->KernelAllocation == 0u)
    return FALSE;
  r = &Resource->DirectFlip;
  a = &r->Allocation;
  return r->Magic == ADMISSION_UMD_DIRECT_FLIP_RESOURCE_MAGIC &&
      r->Version == ADMISSION_UMD_DIRECT_FLIP_RESOURCE_VERSION &&
      (r->SegmentId == 2u || r->SegmentId == 3u) && r->Linear == 1u &&
      r->Reserved == 0u &&
      AdmissionAllocationDescriptionValid(a) &&
      a->BytesPerPixel == 4u && a->CpuVisible == 0u &&
      ((a->Format == (UINT)D3DDDIFMT_A8R8G8B8 && r->Displayable == 1u) ||
       (a->Format == (UINT)D3DDDIFMT_A8B8G8R8 && r->Displayable == 0u));
}

/* SetDisplayMode: the BGRA8 primary above, or an RGBA8 one of an offered mode's
 * geometry. Whether RGBA8 can be the source mode is the KMD's answer (its mode
 * list has A8B8G8R8 only while the broker scans RGBA8888 out). */
static BOOLEAN AdmissionUmdResourceIsModePrimary(
    const ADMISSION_UMD_RESOURCE *Resource) {
  const ADMISSION_ALLOCATION_DESCRIPTION *a;
  if (AdmissionUmdResourceIsExact(Resource))
    return TRUE;
  if (!AdmissionUmdResourceIsPresentable(Resource))
    return FALSE;
  a = &Resource->DirectFlip.Allocation;
  return a->Format == (UINT)D3DDDIFMT_A8B8G8R8 &&
                 AppleAgxFixedPanelPrimaryGeometryOffered(
                     a->Width, a->Height, a->Pitch, a->Size)
             ? TRUE
             : FALSE;
}

static HRESULT AdmissionUmdSubmitClear(
    ADMISSION_UMD_DEVICE *Device, ADMISSION_UMD_RESOURCE *Resource,
    const AGX_WIN32_CLEAR_REQUEST *Request) {
  D3DDDICB_RENDER render;
  APPLE_AGX_U32 commandBytes = 0u;
  APPLE_AGX_WIN32_ABI_RESULT build;
  HRESULT result;
  if (Device == NULL || !AdmissionUmdResourceIsExact(Resource) ||
      Request == NULL || Request->Generation != Device->Win32Generation ||
      Device->KernelCallbacks == NULL ||
      Device->KernelCallbacks->pfnRenderCb == NULL ||
      Device->KernelContext == NULL || Device->CommandBuffer == NULL ||
      Device->CommandBufferSize < sizeof(APPLE_AGX_WIN32_COMMAND_HEADER) ||
      Device->AllocationList == NULL || Device->AllocationListSize < 1u ||
      Device->PatchList == NULL)
    return E_INVALIDARG;
  build = AgxWin32TransportBuildClear(
      Request, Device->CommandBuffer, Device->CommandBufferSize,
      &commandBytes);
  if (build != AppleAgxWin32AbiSuccess)
    return E_INVALIDARG;
  ZeroMemory(&Device->AllocationList[0], sizeof(Device->AllocationList[0]));
  Device->AllocationList[0].hAllocation = Resource->KernelAllocation;
  Device->AllocationList[0].WriteOperation = 1u;
  ZeroMemory(&render, sizeof(render));
  render.CommandLength = commandBytes;
  render.CommandOffset = 0u;
  render.NumAllocations = 1u;
  render.NumPatchLocations = 0u;
  render.hContext = Device->KernelContext;
  if (!AdmissionUmdNextRenderSequence(Device, &render.RenderCBSequence))
    return E_FAIL;
  result = Device->KernelCallbacks->pfnRenderCb(
      Device->RuntimeDevice.handle, &render);
  if (FAILED(result))
    return result;
  if (render.pNewCommandBuffer == NULL || render.NewCommandBufferSize == 0u ||
      render.pNewAllocationList == NULL || render.NewAllocationListSize == 0u ||
      render.pNewPatchLocationList == NULL ||
      render.NewPatchLocationListSize == 0u)
    return E_FAIL;
  Device->CommandBuffer = render.pNewCommandBuffer;
  Device->CommandBufferSize = render.NewCommandBufferSize;
  Device->AllocationList = render.pNewAllocationList;
  Device->AllocationListSize = render.NewAllocationListSize;
  Device->PatchList = render.pNewPatchLocationList;
  Device->PatchListSize = render.NewPatchLocationListSize;
  return S_OK;
}

/* EXP1329 receipt-only: with FL 11_0 reported, dwm.exe, LogonUI and
 * M365Copilot fault at address 0 and the buffered trace loses their last
 * lines. A call to address 0 leaves its return address in LR (ARM64) or at
 * [ESP]/[RSP] (x86/x64): record that and the first stack words that point
 * into a module, as module-name prefix and offset, flush, and continue the
 * search (the process fails exactly as before). */
static PVOID AdmissionUmdNullCallHandler;
/* AdmissionUmdDeviceIds: umd_internal.h (PL-1b). */


/* Leaves the thread's last error: a program may read it after a fault it
 * handles itself. */
static void AdmissionUmdModuleOffset(ULONG_PTR Address, UINT *Name,
                                     UINT *Offset) {
  const DWORD saved = GetLastError();
  HMODULE module = NULL;
  WCHAR path[MAX_PATH];
  PCWSTR leaf = NULL;
  Name[0] = Name[1] = 0u;
  *Offset = (UINT)Address;
  if (Address == 0u ||
      !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          (LPCWSTR)Address, &module) ||
      module == NULL) {
    SetLastError(saved);
    return;
  }
  *Offset = (UINT)(Address - (ULONG_PTR)module);
  if (GetModuleFileNameW(module, path, MAX_PATH) != 0u) {
    leaf = path;
    for (PCWSTR c = path; *c != 0; ++c)
      if (*c == L'\\') leaf = c + 1;
    for (UINT i = 0; i < 8u && leaf[i] != 0; ++i)
      Name[i / 4u] |= (UINT)(leaf[i] & 0x7f) << (8u * (i % 4u));
  }
  SetLastError(saved);
}

static LONG CALLBACK AdmissionUmdNullCall(EXCEPTION_POINTERS *Info) {
  const ULONG_PTR *stack;
  ULONG_PTR caller;
  UINT values[16] = {0};
  UINT found = 0u;
  if (Info == NULL || Info->ExceptionRecord == NULL ||
      Info->ContextRecord == NULL ||
      Info->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
      Info->ExceptionRecord->ExceptionAddress != NULL)
    return EXCEPTION_CONTINUE_SEARCH;
#if defined(_M_ARM64)
  caller = (ULONG_PTR)Info->ContextRecord->Lr;
  stack = (const ULONG_PTR *)Info->ContextRecord->Sp;
#elif defined(_M_X64)
  stack = (const ULONG_PTR *)Info->ContextRecord->Rsp;
  caller = stack != NULL ? stack[0] : 0u;
#else
  stack = (const ULONG_PTR *)Info->ContextRecord->Esp;
  caller = stack != NULL ? stack[0] : 0u;
#endif
  values[0] = GetCurrentThreadId();
  AdmissionUmdModuleOffset(caller, &values[1], &values[3]);
  for (UINT i = 1u; stack != NULL && i < 48u && found < 4u; ++i) {
    UINT name[2], offset;
    AdmissionUmdModuleOffset(stack[i], name, &offset);
    if (name[0] == 0u) continue;
    values[4u + 3u * found] = name[0];
    values[5u + 3u * found] = name[1];
    values[6u + 3u * found] = offset;
    ++found;
  }
  AdmissionUmdDiagnostic("reject-null-call", E_POINTER, values, 16u);
  AdmissionUmdDiagnosticFlush();
  return EXCEPTION_CONTINUE_SEARCH;
}

/* A fault in any module of the process (EXP3286: the D3D9 layer read
 * through a bad pointer after a failure, and only a crash dump said so).
 * Programs also raise and handle such faults on purpose, so each site gets
 * one line and the last, fatal one is not lost behind a repeated one:
 * reject-fault {tid, module name prefix (2 words), offset, access (0 read,
 * 1 write, 8 execute), address low word, site number}, hr the exception
 * code. */
#define ADMISSION_UMD_FAULT_SITES 64u
static void AdmissionUmdFaultSite(const EXCEPTION_RECORD *Record) {
  static PVOID volatile sites[ADMISSION_UMD_FAULT_SITES];
  PVOID address = Record->ExceptionAddress;
  UINT values[7] = {0};
  UINT i;
  if (address == NULL ||
      (Record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
       Record->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
       Record->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO))
    return;
  for (i = 0u; i < ADMISSION_UMD_FAULT_SITES; ++i) {
    PVOID seen = InterlockedCompareExchangePointer(&sites[i], address, NULL);
    if (seen == address) return;
    if (seen == NULL) break;
  }
  if (i == ADMISSION_UMD_FAULT_SITES) return;
  values[0] = GetCurrentThreadId();
  AdmissionUmdModuleOffset((ULONG_PTR)address, &values[1], &values[3]);
  if (Record->NumberParameters >= 2u) {
    values[4] = (UINT)Record->ExceptionInformation[0];
    values[5] = (UINT)Record->ExceptionInformation[1];
  }
  values[6] = i;
  AdmissionUmdDiagnostic("reject-fault", (HRESULT)Record->ExceptionCode,
                         values, 7u);
  AdmissionUmdDiagnosticFlush();
}

/* EXP1332 receipt-only: on the FL 11_0 desktop WindowsTerminal.exe fails
 * fast in ucrtbase (abort from std::terminate), closing the consoles it
 * hosts, with no driver refusal recorded. The unhandled C++ exception passes
 * the vectored handlers first: record the first 32 MSVC C++ throws of a
 * process -- the thrown type's name prefix, the object's first words (a
 * wil::ResultException holds its HRESULT and source line there) and the
 * first four stack words that point into a module other than the throw
 * machinery -- and continue the search unchanged. */
static volatile LONG AdmissionUmdCxxThrows;
/* EXP2359 (architect 2026-11-12): the first 32 throws ended in DWM's second
 * output cycle of 91. After them, keep recording ddisplay ResultExceptions and
 * d3d11 _com_errors (up to 256 more per process), copy the FailureInfo strings,
 * and count every throw by site (first frame + line) per output cycle; the
 * counts are written at each SetDisplayMode (AdmissionUmdCxxSiteFlush). */
static volatile LONG AdmissionUmdCxxExtra;
#define ADMISSION_UMD_CXX_SITES 16u
typedef struct _ADMISSION_UMD_CXX_SITE {
  UINT Name[2];
  UINT Offset;
  UINT Line;
  UINT Count;
} ADMISSION_UMD_CXX_SITE;
static SRWLOCK AdmissionUmdCxxSiteLock = SRWLOCK_INIT;
static ADMISSION_UMD_CXX_SITE AdmissionUmdCxxSites[ADMISSION_UMD_CXX_SITES];
static UINT AdmissionUmdCxxSiteOverflow;
static UINT AdmissionUmdCxxCycle;

/* TRUE: the first throw of its site since the last flush */
static BOOL AdmissionUmdCxxSiteCount(const UINT *Frame, UINT Line) {
  UINT i;
  BOOL first = FALSE;
  AcquireSRWLockExclusive(&AdmissionUmdCxxSiteLock);
  for (i = 0u; i < ADMISSION_UMD_CXX_SITES; ++i) {
    ADMISSION_UMD_CXX_SITE *site = &AdmissionUmdCxxSites[i];
    if (site->Count != 0u && site->Name[0] == Frame[0] &&
        site->Name[1] == Frame[1] && site->Offset == Frame[2] &&
        site->Line == Line) {
      ++site->Count;
      break;
    }
    if (site->Count == 0u) {
      site->Name[0] = Frame[0];
      site->Name[1] = Frame[1];
      site->Offset = Frame[2];
      site->Line = Line;
      site->Count = 1u;
      first = TRUE;
      break;
    }
  }
  if (i == ADMISSION_UMD_CXX_SITES) ++AdmissionUmdCxxSiteOverflow;
  ReleaseSRWLockExclusive(&AdmissionUmdCxxSiteLock);
  return first;
}

/* One row per throw site seen since the previous SetDisplayMode:
 * {cycle, module name prefix (2 words), first-frame offset, line, count},
 * then a closing row {cycle, sites, overflow}. */
static void AdmissionUmdCxxSiteFlush(void) {
  ADMISSION_UMD_CXX_SITE sites[ADMISSION_UMD_CXX_SITES];
  UINT overflow, cycle, n = 0u;
  AcquireSRWLockExclusive(&AdmissionUmdCxxSiteLock);
  memcpy(sites, AdmissionUmdCxxSites, sizeof(sites));
  ZeroMemory(AdmissionUmdCxxSites, sizeof(AdmissionUmdCxxSites));
  overflow = AdmissionUmdCxxSiteOverflow;
  AdmissionUmdCxxSiteOverflow = 0u;
  cycle = ++AdmissionUmdCxxCycle;
  ReleaseSRWLockExclusive(&AdmissionUmdCxxSiteLock);
  for (UINT i = 0u; i < ADMISSION_UMD_CXX_SITES && sites[i].Count != 0u; ++i) {
    UINT values[6] = {cycle, sites[i].Name[0], sites[i].Name[1],
                      sites[i].Offset, sites[i].Line, sites[i].Count};
    AdmissionUmdDiagnostic("measure-cxx-cycle-site", S_OK, values, 6u);
    ++n;
  }
  {
    UINT values[3] = {cycle, n, overflow};
    AdmissionUmdDiagnostic("measure-cxx-cycle-end", S_OK, values, 3u);
  }
}

/* Up to 47 characters of a FailureInfo string (narrow, or wide narrowed to
 * its low byte) as one row {tid, which, 12 words}: 1 pszFile, 2 pszFunction,
 * 3 pszCode, 4 pszMessage. Caller is inside __try; never inlined, so a
 * fault on a bad string is raised in a callee, which clang-cl's __try covers. */
static __declspec(noinline) void AdmissionUmdCxxString(UINT Tid, UINT Which,
                                                       const void *Text,
                                                       BOOL Wide) {
  UINT values[14] = {0};
  values[0] = Tid;
  values[1] = Which;
  if (Text == NULL) return;
  for (UINT i = 0u; i < 47u; ++i) {
    UINT c = Wide ? (UINT)((const WCHAR *)Text)[i] : (UINT)((const BYTE *)Text)[i];
    if (c == 0u) break;
    values[2u + i / 4u] |= (c & 0xffu) << (8u * (i % 4u));
  }
  AdmissionUmdDiagnostic("reject-cxx-string", E_UNEXPECTED, values, 14u);
}

static BOOLEAN AdmissionUmdThrowMachinery(const UINT *Name) {
  UINT lower = Name[0] | 0x20202020u;
  return lower == 0x6e72656bu /* kern */ || lower == 0x75726376u /* vcru */ ||
         lower == 0x74726375u /* ucrt */ || lower == 0x6c64746eu /* ntdl */;
}

/* Every load from the thrown object and the throw information happens here,
 * in a function that is never inlined and is only called inside the
 * caller's __try. clang-cl (the x86 and x64 UMD builds) without async
 * exceptions only covers faults raised by callees of a __try body, not a
 * faulting load in the same function (PORTAL2-DIAG-2026-12-16). A rethrow
 * (throw information NULL), a short record, or on 64-bit a missing image
 * base records no type name and no object words. */
static __declspec(noinline) void AdmissionUmdCxxThrowWalk(
    const EXCEPTION_RECORD *Record, UINT *Thrown, UINT *More,
    const void **Strings) {
  uintptr_t info, base;
  const char *name;
  const BYTE *object;
#if defined(_WIN64)
  const int imageRelative = 1;
  const uint32_t nameOffset = ADMISSION_UMD_CXX_NAME_OFFSET_64;
#else
  const int imageRelative = 0;
  const uint32_t nameOffset = ADMISSION_UMD_CXX_NAME_OFFSET_32;
#endif
  if (!AdmissionUmdCxxThrowWalkable(
          Record->ExceptionCode, Record->NumberParameters,
          Record->ExceptionInformation[0], Record->ExceptionInformation[2],
          Record->ExceptionInformation[3], imageRelative, &info, &base))
    return;
  name = AdmissionUmdCxxThrowTypeName(info, base, nameOffset);
  for (UINT i = 0u; name != NULL && i < 8u && name[i] != 0; ++i)
    Thrown[1u + i / 4u] |= (UINT)(BYTE)name[i] << (8u * (i % 4u));
  object = (const BYTE *)Record->ExceptionInformation[1];
  for (UINT i = 0u; object != NULL && i < 8u; ++i)
    Thrown[3u + i] = ((const UINT *)object)[i];
  for (UINT i = 0u; object != NULL && i < 16u; ++i)
    More[i] = ((const UINT *)object)[8u + i];
#if defined(_WIN64)
  /* wil::ResultException FailureInfo (64-bit): pszMessage at object +48,
   * pszCode +64, pszFunction +72, pszFile +80 (EXP2359 decode: threadId
   * at word 14 matched every row). */
  if (object != NULL && Thrown[1] == 0x75736552u /* "Resu" */) {
    Strings[0] = *(const void *const *)(object + 80);
    Strings[1] = *(const void *const *)(object + 72);
    Strings[2] = *(const void *const *)(object + 64);
    Strings[3] = *(const void *const *)(object + 48);
  }
#else
  UNREFERENCED_PARAMETER(Strings);
#endif
}

static void AdmissionUmdCxxThrowReceipt(EXCEPTION_POINTERS *Info) {
  const EXCEPTION_RECORD *record = Info->ExceptionRecord;
  const ULONG_PTR *stack;
  UINT thrown[11] = {0};
  UINT frames[13] = {0};
  /* S2-1e: words 8..23 of the thrown object (a wil::ResultException keeps its
   * FailureInfo -- type, flags, hr, status, failureId -- past the first 8). */
  UINT more[16] = {0};
  UINT found = 0u;
  const void *strings[4] = {NULL, NULL, NULL, NULL};
  BOOL keep, first;
  thrown[0] = frames[0] = GetCurrentThreadId();
  __try {
    AdmissionUmdCxxThrowWalk(record, thrown, more, strings);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
#if defined(_M_ARM64)
  stack = (const ULONG_PTR *)Info->ContextRecord->Sp;
#elif defined(_M_X64)
  stack = (const ULONG_PTR *)Info->ContextRecord->Rsp;
#else
  stack = (const ULONG_PTR *)Info->ContextRecord->Esp;
#endif
  for (UINT i = 0u; stack != NULL && i < 192u && found < 4u; ++i) {
    UINT name[2], offset;
    AdmissionUmdModuleOffset(stack[i], name, &offset);
    if (name[0] == 0u || AdmissionUmdThrowMachinery(name)) continue;
    frames[1u + 3u * found] = name[0];
    frames[2u + 3u * found] = name[1];
    frames[3u + 3u * found] = offset;
    ++found;
  }
  first = AdmissionUmdCxxSiteCount(&frames[1],
                           thrown[1] == 0x75736552u ? more[14] : 0u);
  keep = InterlockedIncrement(&AdmissionUmdCxxThrows) <= 32;
  if (!keep) {
    UINT lower = frames[1] | 0x20202020u;
    BOOL ddisplayResult = thrown[1] == 0x75736552u && lower == 0x70736964u; /* "ddis" */
    BOOL d3d11Com = thrown[1] == 0x6d6f635fu /* "_com" */ && lower == 0x31643364u; /* "d3d1" */
    /* a game's last throw came from a place not seen before (EXP3286), behind
     * 32 repeats of an earlier one */
    keep = (ddisplayResult || d3d11Com || first) &&
           InterlockedIncrement(&AdmissionUmdCxxExtra) <= 256;
  }
  if (!keep) return;
  AdmissionUmdDiagnostic("reject-cxx-throw", E_UNEXPECTED, thrown, 11u);
  AdmissionUmdDiagnostic("reject-cxx-stack", E_UNEXPECTED, frames, 13u);
  AdmissionUmdDiagnostic("reject-cxx-object", E_UNEXPECTED, more, 16u);
  __try {
    for (UINT i = 0u; i < 4u; ++i)
      AdmissionUmdCxxString(thrown[0], i + 1u, strings[i], i == 3u);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
  }
  AdmissionUmdDiagnosticFlush();
}

/* EXP1333 receipt-only: WindowsTerminal's fail-fast is abort()
 * (FAST_FAIL_FATAL_APP_EXIT) with no C++ throw before it -- a throw inside a
 * noexcept function compiles to std::terminate. abort() raises SIGABRT in
 * the shared ucrtbase first, so this handler records the first eight frames
 * outside the CRT and this UMD, flushes the trace, and hands over to the
 * handler it replaced; abort then fails fast exactly as before. */
typedef void (__cdecl *ADMISSION_UMD_SIGNAL_HANDLER)(int);
static ADMISSION_UMD_SIGNAL_HANDLER AdmissionUmdPreviousAbort;
static BOOLEAN AdmissionUmdAbortInstalled;

/* EXP1334: the filtered frames came back empty, so the handler also writes
 * one minidump per process beside the trace file (<trace>.abort-<pid>.dmp)
 * and records the first raw frames. */
typedef BOOL (WINAPI *ADMISSION_UMD_MINIDUMP)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
    PMINIDUMP_EXCEPTION_INFORMATION, PMINIDUMP_USER_STREAM_INFORMATION,
    PMINIDUMP_CALLBACK_INFORMATION);

static void AdmissionUmdAbortDump(void) {
  static volatile LONG dumped;
  WCHAR path[MAX_PATH];
  WCHAR digits[12];
  DWORD length, pid = GetCurrentProcessId();
  UINT count = 0u;
  HMODULE dbghelp;
  ADMISSION_UMD_MINIDUMP write;
  HANDLE file;
  if (InterlockedExchange(&dumped, 1) != 0) return;
  length = GetEnvironmentVariableW(L"APPLE_AGX_UMD_TRACE_FILE", path, MAX_PATH);
  if (length == 0u || length + 32u >= MAX_PATH) return;
  do { digits[count++] = (WCHAR)(L'0' + pid % 10u); pid /= 10u; } while (pid != 0u);
  for (PCWSTR suffix = L".abort-"; *suffix != 0; ++suffix) path[length++] = *suffix;
  while (count != 0u) path[length++] = digits[--count];
  for (PCWSTR suffix = L".dmp"; *suffix != 0; ++suffix) path[length++] = *suffix;
  path[length] = 0;
  dbghelp = LoadLibraryExW(L"dbghelp.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  write = dbghelp != NULL
      ? (ADMISSION_UMD_MINIDUMP)GetProcAddress(dbghelp, "MiniDumpWriteDump") : NULL;
  if (write == NULL) return;
  file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL, NULL);
  if (file == INVALID_HANDLE_VALUE) return;
  (void)write(GetCurrentProcess(), GetCurrentProcessId(), file,
              (MINIDUMP_TYPE)(MiniDumpWithThreadInfo |
                              MiniDumpWithIndirectlyReferencedMemory |
                              MiniDumpWithUnloadedModules),
              NULL, NULL, NULL);
  CloseHandle(file);
}

static void __cdecl AdmissionUmdAbortReceipt(int Signal) {
  PVOID backtrace[48];
  UINT frames[13] = {0}, more[13] = {0};
  UINT found = 0u;
  HMODULE self = NULL;
  USHORT count = CaptureStackBackTrace(0u, ARRAYSIZE(backtrace), backtrace, NULL);
  (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)&AdmissionUmdPreviousAbort, &self);
  frames[0] = more[0] = GetCurrentThreadId();
  {
    UINT raw[13] = {0};
    raw[0] = count;
    for (USHORT i = 0u; i < count && i < 4u; ++i)
      AdmissionUmdModuleOffset((ULONG_PTR)backtrace[i], &raw[1u + 3u * i],
                               &raw[3u + 3u * i]);
    AdmissionUmdDiagnostic("reject-abort-raw", E_ABORT, raw, 13u);
  }
  for (USHORT i = 0u; i < count && found < 8u; ++i) {
    UINT name[2], offset;
    HMODULE module = NULL;
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)backtrace[i], &module) && module == self)
      continue;
    AdmissionUmdModuleOffset((ULONG_PTR)backtrace[i], name, &offset);
    if (name[0] == 0u || AdmissionUmdThrowMachinery(name)) continue;
    UINT *out = found < 4u ? frames : more;
    UINT slot = found % 4u;
    out[1u + 3u * slot] = name[0];
    out[2u + 3u * slot] = name[1];
    out[3u + 3u * slot] = offset;
    ++found;
  }
  AdmissionUmdDiagnostic("reject-abort-stack", E_ABORT, frames, 13u);
  if (found > 4u)
    AdmissionUmdDiagnostic("reject-abort-stack", E_ABORT, more, 13u);
  AdmissionUmdDiagnosticFlush();
  AdmissionUmdAbortDump();
  if (AdmissionUmdPreviousAbort != SIG_DFL &&
      AdmissionUmdPreviousAbort != SIG_IGN &&
      AdmissionUmdPreviousAbort != SIG_ERR &&
      AdmissionUmdPreviousAbort != NULL)
    AdmissionUmdPreviousAbort(Signal);
}

static LONG CALLBACK AdmissionUmdFaultReceipt(EXCEPTION_POINTERS *Info) {
  if (Info != NULL && Info->ExceptionRecord != NULL && Info->ContextRecord != NULL &&
      Info->ExceptionRecord->ExceptionCode == 0xE06D7363u &&
      Info->ExceptionRecord->NumberParameters >= 3u &&
      Info->ExceptionRecord->ExceptionInformation[0] == 0x19930520u)
    AdmissionUmdCxxThrowReceipt(Info);
  if (Info != NULL && Info->ExceptionRecord != NULL &&
      AdmissionUmdMeasureEnabled())
    AdmissionUmdFaultSite(Info->ExceptionRecord);
  return AdmissionUmdNullCall(Info);
}

BOOL WINAPI DllMain(HINSTANCE Instance, DWORD Reason, LPVOID Reserved) {
  UNREFERENCED_PARAMETER(Instance);
  UNREFERENCED_PARAMETER(Reserved);
  if (Reason == DLL_PROCESS_ATTACH && AdmissionUmdNullCallHandler == NULL)
    AdmissionUmdNullCallHandler =
        AddVectoredExceptionHandler(0u, AdmissionUmdFaultReceipt);
  if (Reason == DLL_PROCESS_ATTACH && !AdmissionUmdAbortInstalled) {
    ADMISSION_UMD_SIGNAL_HANDLER previous =
        signal(SIGABRT, AdmissionUmdAbortReceipt);
    if (previous != SIG_ERR) {
      AdmissionUmdPreviousAbort = previous;
      AdmissionUmdAbortInstalled = TRUE;
    }
  }
  if (Reason == DLL_PROCESS_DETACH) {
    /* The process leaves by itself (ExitProcess). Without this line at the end
     * of a trace it was killed, faulted, or still runs. */
    if (Reserved != NULL) {
      const UINT values[] = {GetCurrentThreadId()};
      AdmissionUmdDiagnosticDetach();
      AdmissionUmdDiagnostic("measure-process-exit", S_OK, values, 1u);
    }
    if (AdmissionUmdNullCallHandler != NULL && Reserved == NULL)
      RemoveVectoredExceptionHandler(AdmissionUmdNullCallHandler);
    /* Unloaded while the process runs: give SIGABRT back, keeping a handler
     * someone installed after ours. */
    if (AdmissionUmdAbortInstalled && Reserved == NULL) {
      ADMISSION_UMD_SIGNAL_HANDLER current =
          signal(SIGABRT, AdmissionUmdPreviousAbort);
      if (current != AdmissionUmdAbortReceipt && current != SIG_ERR)
        (void)signal(SIGABRT, current);
      AdmissionUmdAbortInstalled = FALSE;
    }
    AdmissionUmdDiagnosticFlush();
  }
  return TRUE;
}

HRESULT APIENTRY OpenAdapter10_2(
    D3D10DDIARG_OPENADAPTER *OpenAdapter) {
#if defined(APPLE_AGX_UMD_NATIVE_FRONTEND)
  return MesaD3d10OpenAdapter10_2(OpenAdapter);
#else
  ADMISSION_UMD_ADAPTER *adapter;
  D3D10_2DDI_ADAPTERFUNCS functions;
  HRESULT queryResult;
  ADMISSION_UMD_TRACE(L"OpenAdapter10_2 ENTER");
  if (OpenAdapter == NULL || OpenAdapter->pAdapterFuncs_2 == NULL ||
      OpenAdapter->pAdapterCallbacks == NULL)
    return E_INVALIDARG;
  adapter = (ADMISSION_UMD_ADAPTER *)HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*adapter));
  if (adapter == NULL)
    return E_OUTOFMEMORY;
  queryResult = AdmissionUmdRuntimeAdapterInitialize(adapter, OpenAdapter);
  if (FAILED(queryResult)) {
    HeapFree(GetProcessHeap(), 0u, adapter);
    return queryResult;
  }
  ZeroMemory(&functions, sizeof(functions));
  functions.pfnCalcPrivateDeviceSize = AdmissionUmdCalcPrivateDeviceSize;
  functions.pfnCreateDevice = AdmissionUmdCreateDevice;
  functions.pfnCloseAdapter = AdmissionUmdCloseAdapter;
  functions.pfnGetSupportedVersions = AdmissionUmdGetSupportedVersions;
  functions.pfnGetCaps = AdmissionUmdGetCaps;
  *OpenAdapter->pAdapterFuncs_2 = functions;
  OpenAdapter->hAdapter.pDrvPrivate = adapter;
  return S_OK;
#endif
}

static SIZE_T APIENTRY AdmissionUmdCalcPrivateDeviceSize(
    D3D10DDI_HADAPTER Adapter,
    const D3D10DDIARG_CALCPRIVATEDEVICESIZE *Args) {
  return AdmissionUmdAdapterFromHandle(Adapter) != NULL && Args != NULL &&
                 Args->Interface == D3DWDDM1_3_DDI_INTERFACE_VERSION
             ? sizeof(ADMISSION_UMD_DEVICE)
             : 0u;
}


static HRESULT APIENTRY AdmissionUmdCreateDevice(
    D3D10DDI_HADAPTER Adapter, D3D10DDIARG_CREATEDEVICE *Args) {
  ADMISSION_UMD_ADAPTER *adapter = AdmissionUmdAdapterFromHandle(Adapter);
  ADMISSION_UMD_DEVICE *device;
  D3DWDDM1_3DDI_DEVICEFUNCS *deviceFunctions;
  DXGI1_3_DDI_BASE_FUNCTIONS *dxgiFunctions;
  HRESULT result;
  ADMISSION_UMD_TRACE(L"CreateDevice ENTER");
  if (adapter == NULL || Args == NULL || Args->hDrvDevice.pDrvPrivate == NULL ||
      Args->Interface != D3DWDDM1_3_DDI_INTERFACE_VERSION ||
      Args->pWDDM1_3DeviceFuncs == NULL ||
      Args->DXGIBaseDDI.pDXGIDDIBaseFunctions4 == NULL)
    return E_INVALIDARG;
  device = (ADMISSION_UMD_DEVICE *)Args->hDrvDevice.pDrvPrivate;
  result = AdmissionUmdRuntimeDeviceInitialize(device, adapter, Args);
  {
    /* EXP1131: device lifetime per process (DWM recreation evidence). */
    UINT values[2] = {(UINT)(ULONG_PTR)device, (UINT)Args->Flags};
    AdmissionUmdDiagnostic("device-create", result, values,
                           (UINT)(sizeof(values) / sizeof(values[0])));
  }
  if (FAILED(result))
    return result;

  deviceFunctions = Args->pWDDM1_3DeviceFuncs;
  ZeroMemory(deviceFunctions, sizeof(*deviceFunctions));
  deviceFunctions->pfnCalcPrivateResourceSize =
      AdmissionUmdCalcPrivateResourceSize;
  deviceFunctions->pfnCalcPrivateOpenedResourceSize =
      AdmissionUmdCalcPrivateOpenedResourceSize;
  deviceFunctions->pfnCreateResource = AdmissionUmdCreateResource;
  deviceFunctions->pfnOpenResource = AdmissionUmdOpenResource;
  deviceFunctions->pfnDestroyResource = AdmissionUmdDestroyResource;
  deviceFunctions->pfnCheckFormatSupport = AdmissionUmdCheckFormatSupport;
  deviceFunctions->pfnFlush = AdmissionUmdFlush;
  deviceFunctions->pfnDestroyDevice = AdmissionUmdDestroyDevice;
  deviceFunctions->pfnCheckDirectFlipSupport =
      AdmissionUmdCheckDirectFlipSupport;

  dxgiFunctions = Args->DXGIBaseDDI.pDXGIDDIBaseFunctions4;
  ZeroMemory(dxgiFunctions, sizeof(*dxgiFunctions));
  dxgiFunctions->pfnPresent = AdmissionUmdPresent;
  dxgiFunctions->pfnSetDisplayMode = AdmissionUmdSetDisplayMode;
  dxgiFunctions->pfnRotateResourceIdentities =
      AdmissionUmdRotateResourceIdentities;
  dxgiFunctions->pfnPresent1 = AdmissionUmdPresent1;
  return S_OK;
}

static HRESULT APIENTRY AdmissionUmdCloseAdapter(D3D10DDI_HADAPTER Adapter) {
  ADMISSION_UMD_ADAPTER *adapter = AdmissionUmdAdapterFromHandle(Adapter);
  if (adapter == NULL)
    return E_INVALIDARG;
  adapter->Magic = 0u;
  HeapFree(GetProcessHeap(), 0u, adapter);
  return S_OK;
}

static HRESULT APIENTRY AdmissionUmdGetSupportedVersions(
    D3D10DDI_HADAPTER Adapter, UINT32 *Entries, UINT64 *Versions) {
  ADMISSION_UMD_TRACE(L"GetSupportedVersions ENTER");
  if (AdmissionUmdAdapterFromHandle(Adapter) == NULL || Entries == NULL)
    return E_INVALIDARG;
  if (Versions != NULL && *Entries < 1u) {
    *Entries = 1u;
    return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
  }
  *Entries = 1u;
  if (Versions != NULL)
    Versions[0] = D3DWDDM1_3_DDI_SUPPORTED;
  return S_OK;
}

static HRESULT APIENTRY AdmissionUmdGetCaps(
    D3D10DDI_HADAPTER Adapter, const D3D10_2DDIARG_GETCAPS *Caps) {
  ADMISSION_UMD_TRACE(L"GetCaps ENTER");
  if (AdmissionUmdAdapterFromHandle(Adapter) == NULL || Caps == NULL ||
      Caps->pData == NULL)
    return E_INVALIDARG;
  switch (Caps->Type) {
  case D3D11DDICAPS_THREADING:
    if (Caps->DataSize != sizeof(D3D11DDI_THREADING_CAPS))
      return E_INVALIDARG;
    ((D3D11DDI_THREADING_CAPS *)Caps->pData)->Caps = 0u;
    return S_OK;
  case D3D11DDICAPS_3DPIPELINESUPPORT:
    if (Caps->DataSize != sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS))
      return E_INVALIDARG;
#if defined(APPLE_AGX_UMD_NATIVE_FRONTEND)
    ADMISSION_UMD_TRACE(L"GetCaps PIPELINE: D3D10_0");
    ((D3D11DDI_3DPIPELINESUPPORT_CAPS *)Caps->pData)->Caps =
        D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(
            D3D11DDI_3DPIPELINELEVEL_10_0);
#else
    ADMISSION_UMD_TRACE(L"GetCaps PIPELINE: no implemented level");
    ((D3D11DDI_3DPIPELINESUPPORT_CAPS *)Caps->pData)->Caps = 0u;
#endif
    return S_OK;
  default:
    return E_NOTIMPL;
  }
}

static SIZE_T APIENTRY AdmissionUmdCalcPrivateResourceSize(
    D3D10DDI_HDEVICE Device,
    const D3D11DDIARG_CREATERESOURCE *CreateResource) {
  ADMISSION_UMD_DIRECT_FLIP_RESOURCE description;
  return AdmissionUmdDeviceFromHandle(Device) != NULL &&
                 AdmissionUmdDescribePrimary(CreateResource, &description)
             ? sizeof(ADMISSION_UMD_RESOURCE)
             : 0u;
}

static SIZE_T APIENTRY AdmissionUmdCalcPrivateOpenedResourceSize(
    D3D10DDI_HDEVICE Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource) {
  return AdmissionUmdDeviceFromHandle(Device) != NULL &&
                 OpenResource != NULL && OpenResource->NumAllocations == 1u
             ? sizeof(ADMISSION_UMD_RESOURCE)
             : 0u;
}

VOID APIENTRY AdmissionUmdCreateResource(
    D3D10DDI_HDEVICE DeviceHandle,
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRESOURCE ResourceHandle,
    D3D10DDI_HRTRESOURCE RuntimeResource) {
  AdmissionUmdCreateResourceWithMetadata(DeviceHandle, CreateResource, ResourceHandle, RuntimeResource, 0u, 0u);
}

VOID AdmissionUmdCreateResourceWithMetadata(
    D3D10DDI_HDEVICE DeviceHandle, const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRESOURCE ResourceHandle, D3D10DDI_HRTRESOURCE RuntimeResource,
    UINT MetadataFlags, UINT CreateFlags) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  ADMISSION_UMD_RESOURCE *resource =
      (ADMISSION_UMD_RESOURCE *)ResourceHandle.pDrvPrivate;
  D3DDDICB_ALLOCATE allocate;
  D3DDDI_ALLOCATIONINFO allocationInfo;
  ADMISSION_UMD_DIRECT_FLIP_RESOURCE description;
  ADMISSION_PRESENT_RESOURCE_DATA resourceData;
  ADMISSION_UMD_RETIREMENT *retirement;
  ADMISSION_UMD_PRIMARY_MAPPING primary;
  HRESULT result;
  if (device == NULL || resource == NULL ||
      RuntimeResource.handle == NULL ||
      !AdmissionUmdDescribeShared(CreateResource, &description)) {
    if (CreateResource != NULL) {
      UINT values[8] = {
          (UINT)CreateResource->Format,
          CreateResource->pPrimaryDesc != NULL ? 1u : 0u,
          CreateResource->BindFlags,
          CreateResource->MiscFlags,
          CreateResource->pMipInfoList != NULL
              ? CreateResource->pMipInfoList[0].TexelWidth : 0u,
          CreateResource->pMipInfoList != NULL
              ? CreateResource->pMipInfoList[0].TexelHeight : 0u,
          CreateResource->SampleDesc.Count,
          CreateResource->ResourceDimension};
      AdmissionUmdDiagnostic("reject-primary", E_INVALIDARG, values,
                             ARRAYSIZE(values));
    }
    AdmissionUmdSetCreateError(device, E_INVALIDARG);
    return;
  }
  /* PITCH-2: the size every open path admits (render_allocation.h), so a
   * surface this create accepts is one every consumer can open. */
  {
    const UINT sizeCheck = AdmissionPresentationSizeCheck(
        description.Allocation.Width, description.Allocation.Height,
        description.Allocation.Size,
        AdmissionUmdPresentationClassMaximumBytes(device));
    if (sizeCheck != ADMISSION_PRESENTATION_SIZE_OK) {
      UINT values[4] = {sizeCheck, description.Allocation.Width,
                        description.Allocation.Height,
                        (UINT)(description.Allocation.Size >> 16)};
      AdmissionUmdDiagnostic("reject-primary-size", E_INVALIDARG, values,
                             ARRAYSIZE(values));
      AdmissionUmdSetCreateError(device, E_INVALIDARG);
      return;
    }
  }
  retirement = AdmissionUmdRetirementCreate();
  if (retirement == NULL) {
    AdmissionUmdSetCreateError(device, E_OUTOFMEMORY);
    return;
  }
  ZeroMemory(resource, sizeof(*resource));
  ZeroMemory(&allocate, sizeof(allocate));
  ZeroMemory(&allocationInfo, sizeof(allocationInfo));
  ZeroMemory(&resourceData, sizeof(resourceData));
  /* BP-1: pPrimaryDesc (D3D10/11) or the D3D12 runtime's HEAP_FLAG_PRIMARY
   * (CreateFlags) makes the allocation a kernel primary on source 0; only
   * pPrimaryDesc makes a mode-setting (device-associated, PL-1) primary
   * (umd_primary_backbuffer.h). */
  primary = AdmissionUmdPrimaryMap(
      CreateResource->pPrimaryDesc != NULL,
      (CreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0u,
      (CreateResource->MiscFlags &
       D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE) != 0u,
      description.Displayable, CreateFlags);
  resourceData.Magic = ADMISSION_PRESENT_RESOURCE_MAGIC;
  resourceData.Version = ADMISSION_PRESENT_RESOURCE_VERSION;
  resourceData.Bytes = sizeof(resourceData);
  resourceData.Format = (UINT)CreateResource->Format;
  /* EXP1038: only scanout-capable (BGRA) resources are written primaries;
   * the KMD admits that flag for A8R8G8B8 GDI-surface allocations only
   * (primary.WrittenPrimary requires description.Displayable). */
  resourceData.Flags = primary.WrittenPrimary != 0u
      ? ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY : 0u;
  resourceData.Flags |= MetadataFlags;
  if (CreateResource->pPrimaryDesc != NULL &&
      CreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Denominator != 0u) {
    resourceData.RefreshNumerator =
        CreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Numerator;
    resourceData.RefreshDenominator =
        CreateResource->pPrimaryDesc->ModeDesc.RefreshRate.Denominator;
  }
  allocate.pPrivateDriverData = &resourceData;
  allocate.PrivateDriverDataSize = sizeof(resourceData);
  allocationInfo.pPrivateDriverData = &description.Allocation;
  allocationInfo.PrivateDriverDataSize = sizeof(description.Allocation);
  allocationInfo.VidPnSourceId = primary.VidPnSourceId;
  allocationInfo.Flags.Primary = primary.AllocationPrimary;
  /* PL-1: a non-shared resource with pPrimaryDesc may become the device's
   * displayed (mode-setting) primary, whose kernel allocation must outlive
   * the runtime's DestroyResource (umd_primary_retention.h). Allocate it
   * device-associated (hResource NULL; Microsoft pfnAllocateCb: "the
   * allocation is associated with the device instead of with a resource",
   * "the difference is semantic") so its release names only the allocation
   * (HandleList), never the runtime resource object (EXP975). Shared
   * resources keep the runtime-owned KM resource. */
  allocate.hResource =
      primary.DeviceAssociated != 0u ? NULL : RuntimeResource.handle;
  allocate.NumAllocations = 1u;
  allocate.pAllocationInfo = &allocationInfo;
  result = device->KernelCallbacks->pfnAllocateCb(
      device->RuntimeDevice.handle, &allocate);
  AdmissionUmdDiagnostic("presentation-allocate",result,NULL,0u);
  {
    /* EXP1124 measurement (unbudgeted): which D3D resources the app creates
     * as presentation allocations, and how often (EXP1123: ~37/s, 41 ms). */
    UINT values[12] = {(UINT)CreateResource->Format, CreateResource->BindFlags,
        CreateResource->MiscFlags, CreateResource->pMipInfoList[0].TexelWidth,
        CreateResource->pMipInfoList[0].TexelHeight,
        CreateResource->pPrimaryDesc != NULL ? 1u : 0u,
        (UINT)allocationInfo.hAllocation, (UINT)allocate.hKMResource};
    AdmissionUmdDeviceIds(device, &values[8]); /* EXP2360 */
    AdmissionUmdDiagnostic("measure-present-resource", result, values,
                           (UINT)(sizeof(values) / sizeof(values[0])));
  }
  {
    /* EXP2360 (architect): the primary descriptor the runtime passed and
     * what this driver put into D3DDDI_ALLOCATIONINFO: {hAllocation, MiscFlags,
     * pPrimaryDesc present, Flags, VidPnSourceId, ModeDesc Width, Height,
     * Format, RefreshRate num/den, ScanlineOrdering, Rotation, Scaling,
     * DriverFlags, AllocationInfo.Flags.Value, AllocationInfo.VidPnSourceId,
     * device pointer low, BP-1: CreateFlags (1 = D3D12 HEAP_FLAG_PRIMARY),
     * Displayable, resource-data Flags}. */
    const DXGI_DDI_PRIMARY_DESC *primaryDesc = CreateResource->pPrimaryDesc;
    UINT values[20] = {(UINT)allocationInfo.hAllocation,
        CreateResource->MiscFlags, primaryDesc != NULL ? 1u : 0u,
        primaryDesc != NULL ? primaryDesc->Flags : 0u,
        primaryDesc != NULL ? (UINT)primaryDesc->VidPnSourceId : 0u,
        primaryDesc != NULL ? primaryDesc->ModeDesc.Width : 0u,
        primaryDesc != NULL ? primaryDesc->ModeDesc.Height : 0u,
        primaryDesc != NULL ? (UINT)primaryDesc->ModeDesc.Format : 0u,
        primaryDesc != NULL ? primaryDesc->ModeDesc.RefreshRate.Numerator : 0u,
        primaryDesc != NULL ? primaryDesc->ModeDesc.RefreshRate.Denominator : 0u,
        primaryDesc != NULL ? (UINT)primaryDesc->ModeDesc.ScanlineOrdering : 0u,
        primaryDesc != NULL ? (UINT)primaryDesc->ModeDesc.Rotation : 0u,
        primaryDesc != NULL ? (UINT)primaryDesc->ModeDesc.Scaling : 0u,
        primaryDesc != NULL ? primaryDesc->DriverFlags : 0u,
        allocationInfo.Flags.Value, (UINT)allocationInfo.VidPnSourceId,
        (UINT)(ULONG_PTR)device, CreateFlags, description.Displayable,
        resourceData.Flags};
    AdmissionUmdDiagnostic("measure-present-primary-desc", result, values, 20u);
  }
  if (FAILED(result) || allocationInfo.hAllocation == 0u) {
    AdmissionUmdRetirementFree(retirement);
    AdmissionUmdSetCreateError(device, FAILED(result) ? result : E_FAIL);
    return;
  }
  resource->Magic = ADMISSION_UMD_RESOURCE_MAGIC;
  resource->RuntimeResource = RuntimeResource;
  resource->KernelAllocation = allocationInfo.hAllocation;
  resource->DirectFlip = description;
  resource->DirectFlip.SegmentId =
      AdmissionUmdPresentationSegment(resourceData.Flags);
  /* EXP3302: what the submissions report (WrittenPrimaries); the KMD's mark in
   * resourceData.Flags is narrower (scan-out storage only). */
  resource->WrittenPrimary = primary.SubmitWritten != 0u;
  resource->DxgiFormat = resourceData.Format;
  retirement->RuntimeResource = RuntimeResource.handle;
  retirement->KernelResource = allocate.hKMResource;
  retirement->KernelAllocation = allocationInfo.hAllocation;
  retirement->Origin = 1u;
  retirement->Primary = primary.RetirementPrimary != 0u;
  retirement->Shared =
      (CreateResource->MiscFlags & D3D10_DDI_RESOURCE_MISC_SHARED) != 0u;
  retirement->DeviceAssociated = allocate.hResource == NULL;
  resource->Retirement = retirement;
}

VOID APIENTRY AdmissionUmdOpenResource(
    D3D10DDI_HDEVICE DeviceHandle,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRESOURCE ResourceHandle,
    D3D10DDI_HRTRESOURCE RuntimeResource) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  ADMISSION_UMD_RESOURCE *resource =
      (ADMISSION_UMD_RESOURCE *)ResourceHandle.pDrvPrivate;
  const D3DDDI_OPENALLOCATIONINFO *info;
  const ADMISSION_ALLOCATION_DESCRIPTION *description;
  const ADMISSION_PRESENT_RESOURCE_DATA *resourceData = NULL;
  ADMISSION_UMD_RETIREMENT *retirement;
  if (OpenResource != NULL && OpenResource->NumAllocations != 0u &&
      OpenResource->pOpenAllocationInfo != NULL) {
    const D3DDDI_OPENALLOCATIONINFO *input = OpenResource->pOpenAllocationInfo;
    UINT values[13] = { OpenResource->NumAllocations,
                      input->PrivateDriverDataSize, 0u, 0u, 0u, 0u, 0u, 0u,
                      (UINT)input->hAllocation };
    AdmissionUmdDeviceIds(device, &values[9]); /* EXP2360 */
    if (input->pPrivateDriverData != NULL &&
        input->PrivateDriverDataSize == sizeof(ADMISSION_ALLOCATION_DESCRIPTION)) {
      const ADMISSION_ALLOCATION_DESCRIPTION *d =
          (const ADMISSION_ALLOCATION_DESCRIPTION *)input->pPrivateDriverData;
      values[2] = d->Format;values[3] = d->Width;values[4] = d->Height;
      values[5] = d->Pitch;values[6] = d->BytesPerPixel;values[7] = d->Type;
    }
    AdmissionUmdDiagnostic("presentation-open", S_OK, values, 8u);
    /* EXP2360: the same row with the opened allocation and the device ids,
     * as "measure-" so DWM's refusals-only session trace keeps it. */
    AdmissionUmdDiagnostic("measure-presentation-open", S_OK, values, ARRAYSIZE(values));
  }
  if (device == NULL || resource == NULL || OpenResource == NULL ||
      RuntimeResource.handle == NULL ||
      OpenResource->NumAllocations != 1u ||
      OpenResource->pOpenAllocationInfo == NULL) {
    AdmissionUmdSetCreateError(device, E_INVALIDARG);
    return;
  }
  if (OpenResource->PrivateDriverDataSize != 0u ||
      OpenResource->pPrivateDriverData != NULL) {
    if (OpenResource->PrivateDriverDataSize != sizeof(*resourceData) ||
        OpenResource->pPrivateDriverData == NULL ||
        !AdmissionPresentResourceDataValid(
            (const ADMISSION_PRESENT_RESOURCE_DATA *)
                OpenResource->pPrivateDriverData)) {
      AdmissionUmdSetCreateError(device, E_INVALIDARG);
      return;
    }
    resourceData = (const ADMISSION_PRESENT_RESOURCE_DATA *)
        OpenResource->pPrivateDriverData;
  }
  retirement = AdmissionUmdRetirementCreate();
  if (retirement == NULL) {
    AdmissionUmdSetCreateError(device, E_OUTOFMEMORY);
    return;
  }
  info = &OpenResource->pOpenAllocationInfo[0];
  description =
      (const ADMISSION_ALLOCATION_DESCRIPTION *)info->pPrivateDriverData;
  if (description == NULL ||
      info->PrivateDriverDataSize != sizeof(*description) ||
      !AdmissionAllocationDescriptionValid(description) ||
      !AdmissionUmdOpenedStorage(resourceData, description) ||
      description->Type != (UINT)D3DKMDT_GDISURFACE_TEXTURE ||
      /* PITCH-2: the create path's size rule, not a separate cap */
      AdmissionPresentationSizeCheck(
          description->Width, description->Height, description->Size,
          AdmissionUmdPresentationClassMaximumBytes(device)) !=
          ADMISSION_PRESENTATION_SIZE_OK ||
      info->hAllocation == 0u) {
    AdmissionUmdRetirementFree(retirement);
    AdmissionUmdSetCreateError(device, E_INVALIDARG);
    return;
  }
  ZeroMemory(resource, sizeof(*resource));
  resource->Magic = ADMISSION_UMD_RESOURCE_MAGIC;
  resource->RuntimeResource = RuntimeResource;
  resource->KernelAllocation = info->hAllocation;
  resource->DirectFlip.Magic = ADMISSION_UMD_DIRECT_FLIP_RESOURCE_MAGIC;
  resource->DirectFlip.Version = ADMISSION_UMD_DIRECT_FLIP_RESOURCE_VERSION;
  resource->DirectFlip.Allocation = *description;
  resource->DirectFlip.SegmentId = AdmissionUmdPresentationSegment(
      resourceData != NULL ? resourceData->Flags : 0u);
  resource->DirectFlip.Linear = 1u;
  /* BP-1: the create rule (AdmissionUmdDescribePrimary) by storage format */
  resource->DirectFlip.Displayable =
      AdmissionUmdStorageDisplayable(description->Format);
  resource->WrittenPrimary = resourceData != NULL &&
      (resourceData->Flags & ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY) != 0u;
  /* Resources created without our resource data (GDI, earlier packages)
   * keep the format their storage implies. */
  resource->DxgiFormat = resourceData != NULL && resourceData->Format != 0u
      ? resourceData->Format
      : description->Format == (UINT)D3DDDIFMT_A8R8G8B8
          ? (UINT)DXGI_FORMAT_B8G8R8A8_UNORM : (UINT)DXGI_FORMAT_R8G8B8A8_UNORM;
  retirement->RuntimeResource = RuntimeResource.handle;
  retirement->KernelResource = OpenResource->hKMResource.handle;
  retirement->KernelAllocation = info->hAllocation;
  retirement->Origin = 2u;
  retirement->Primary = FALSE;
  retirement->Shared = TRUE;
  resource->Retirement = retirement;
}

/* EXP975: this is a D3D10-DDI driver without free threading, so the runtime
 * frees hRTResource when DestroyResource returns. A deallocation that names
 * the runtime resource (opened, shared, primary, or KM-resource allocations)
 * must therefore run before DestroyResource returns; only HandleList
 * deallocations may be deferred. */
static BOOL AdmissionUmdRetirementNeedsRuntimeResource(
    const ADMISSION_UMD_RETIREMENT *Retirement) {
  return Retirement->Origin == 2u || Retirement->Primary ||
      Retirement->Shared || Retirement->KernelResource != 0u;
}

HRESULT AdmissionUmdReleaseRuntimeResource(
    D3D10DDI_HDEVICE DeviceHandle, D3D10DDI_HRESOURCE ResourceHandle) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  ADMISSION_UMD_RESOURCE *resource =
      AdmissionUmdResourceFromHandle(ResourceHandle);
  ADMISSION_UMD_RETIREMENT *retirement;
  HRESULT result;
  if (device == NULL || resource == NULL)
    return E_INVALIDARG;
  retirement = resource->Retirement;
  if (retirement == NULL ||
      !AdmissionUmdRetirementNeedsRuntimeResource(retirement))
    return S_OK;
  /* The runtime handle dies with this call either way: never retain it. */
  resource->Retirement = NULL;
  /* PL-1: the displayed primary's device-associated allocation stays. */
  if (AdmissionUmdRetentionDestroy(&device->PrimaryRetention, retirement,
                                   (unsigned int)retirement->KernelAllocation,
                                   retirement->DeviceAssociated)) {
    AdmissionUmdRetentionReceipt(device, (UINT)retirement->KernelAllocation,
                                 1u, S_OK);
    return S_OK;
  }
  result = AdmissionUmdRetirementDeallocate(&device->Retirement, retirement);
  {
    /* EXP2360: {allocation, path 1 = runtime release, HRESULT, device}. */
    UINT values[5] = {(UINT)retirement->KernelAllocation, 1u, (UINT)result,
        (UINT)(size_t)device, (UINT)((unsigned long long)(size_t)device >> 32)};
    AdmissionUmdDiagnostic("measure-presentation-dealloc", result, values, 5u);
  }
  AdmissionUmdRetirementFree(retirement);
  return result;
}

VOID APIENTRY AdmissionUmdDestroyResource(
    D3D10DDI_HDEVICE DeviceHandle, D3D10DDI_HRESOURCE ResourceHandle) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  ADMISSION_UMD_RESOURCE *resource =
      AdmissionUmdResourceFromHandle(ResourceHandle);
  ADMISSION_UMD_RETIREMENT *retirement;
  HRESULT result;
  if (device == NULL || resource == NULL) {
    AdmissionUmdSetError(device, E_INVALIDARG);
    return;
  }
  retirement = resource->Retirement;
  {
    /* EXP2360: every destroy, also without a retirement record (Origin
     * 0xffffffff then), with the resource's allocation and the UMD device
     * pointer (matches the SetDisplayMode / MPO present rows). */
    UINT values[6] = {retirement != NULL ? (UINT)retirement->KernelAllocation
                                         : (UINT)resource->KernelAllocation,
        retirement != NULL ? retirement->Origin : 0xffffffffu,
        retirement != NULL && retirement->Shared ? 1u : 0u,
        retirement != NULL && retirement->Primary ? 1u : 0u,
        (UINT)(size_t)device,
        (UINT)((unsigned long long)(size_t)device >> 32)};
    AdmissionUmdDiagnostic("measure-present-destroy", S_OK, values,
                           (UINT)(sizeof(values) / sizeof(values[0])));
  }
  ZeroMemory(resource, sizeof(*resource));
  if (retirement == NULL)
    return;
  /* PL-1: the displayed primary's device-associated allocation stays. */
  if (AdmissionUmdRetentionDestroy(&device->PrimaryRetention, retirement,
                                   (unsigned int)retirement->KernelAllocation,
                                   retirement->DeviceAssociated)) {
    AdmissionUmdRetentionReceipt(device, (UINT)retirement->KernelAllocation,
                                 1u, S_OK);
    return;
  }
  if (AdmissionUmdRetirementNeedsRuntimeResource(retirement)) {
    result = AdmissionUmdRetirementDeallocate(&device->Retirement, retirement);
    {
      /* EXP2360: path 2 = destroy, runtime-resource retirement. */
      UINT values[5] = {(UINT)retirement->KernelAllocation, 2u, (UINT)result,
          (UINT)(size_t)device, (UINT)((unsigned long long)(size_t)device >> 32)};
      AdmissionUmdDiagnostic("measure-presentation-dealloc", result, values, 5u);
    }
    AdmissionUmdRetirementFree(retirement);
    if (FAILED(result))
      AdmissionUmdSetError(device, result);
    return;
  }
  if (retirement->Primary && !retirement->Shared) {
    result = AdmissionUmdRetirementDeallocate(&device->Retirement, retirement);
    {
      /* EXP2360: path 3 = destroy of a non-shared primary. */
      UINT values[5] = {(UINT)retirement->KernelAllocation, 3u, (UINT)result,
          (UINT)(size_t)device, (UINT)((unsigned long long)(size_t)device >> 32)};
      AdmissionUmdDiagnostic("measure-presentation-dealloc", result, values, 5u);
    }
    if (FAILED(result)) {
      AdmissionUmdRetirementQueue(&device->Retirement, retirement);
      AdmissionUmdSetError(device, result);
      return;
    }
    AdmissionUmdRetirementFree(retirement);
  } else {
    {
      /* EXP2360: path 4 = shared or non-primary, deallocation deferred to
       * the retirement queue (no callback yet; HRESULT S_OK). */
      UINT values[5] = {(UINT)retirement->KernelAllocation, 4u, 0u,
          (UINT)(size_t)device, (UINT)((unsigned long long)(size_t)device >> 32)};
      AdmissionUmdDiagnostic("measure-presentation-dealloc", S_OK, values, 5u);
    }
    AdmissionUmdRetirementQueue(&device->Retirement, retirement);
  }
}

static VOID APIENTRY AdmissionUmdCheckFormatSupport(
    D3D10DDI_HDEVICE DeviceHandle, DXGI_FORMAT Format,
    UINT *FormatSupport) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  if (device == NULL || FormatSupport == NULL) {
    AdmissionUmdSetError(device, E_INVALIDARG);
    return;
  }
  if (Format != DXGI_FORMAT_B8G8R8A8_UNORM) {
    *FormatSupport = 0u;
    return;
  }
  *FormatSupport = D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET;
}

static BOOL APIENTRY AdmissionUmdFlush(D3D10DDI_HDEVICE DeviceHandle,
                                       UINT FlushFlags) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  UNREFERENCED_PARAMETER(FlushFlags);
  if (device == NULL)
    return FALSE;
  return AdmissionUmdRetirementDrain(&device->Retirement);
}

static VOID APIENTRY AdmissionUmdDestroyDevice(D3D10DDI_HDEVICE DeviceHandle) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  BOOL consumed = FALSE;
  HRESULT result = AdmissionUmdRuntimeDeviceFinalize(device, &consumed);
  {
    UINT values[1] = {(UINT)(ULONG_PTR)device};
    AdmissionUmdDiagnostic("device-destroy", result, values, 1u);
  }
  if (FAILED(result) && !consumed)
    AdmissionUmdSetError(device, result);
}


static VOID APIENTRY AdmissionUmdCheckDirectFlipSupport(
    D3D10DDI_HDEVICE DeviceHandle, D3D10DDI_HRESOURCE CurrentHandle,
    D3D10DDI_HRESOURCE CandidateHandle, UINT Flags, BOOL *Supported) {
  ADMISSION_UMD_DEVICE *device = AdmissionUmdDeviceFromHandle(DeviceHandle);
  ADMISSION_UMD_RESOURCE *current =
      AdmissionUmdResourceFromHandle(CurrentHandle);
  ADMISSION_UMD_RESOURCE *candidate =
      AdmissionUmdResourceFromHandle(CandidateHandle);
  if (Supported == NULL) {
    AdmissionUmdSetError(device, E_INVALIDARG);
    return;
  }
  *Supported = device != NULL && current != NULL && candidate != NULL &&
                       AdmissionUmdDirectFlipCompatible(
                           &current->DirectFlip, &candidate->DirectFlip,
                           Flags, (UINT)D3DDDIFMT_A8R8G8B8)
                   ? TRUE
                   : FALSE;
}

HRESULT AdmissionUmdSubmitPresent(ADMISSION_UMD_DEVICE *Device,
                                         ADMISSION_UMD_RESOURCE *Source,
                                         const ADMISSION_UMD_RESOURCE *Destination,
                                         PVOID DxgiContext) {
  DXGIDDICB_PRESENT present;
  if (Device == NULL || !AdmissionUmdResourceIsPresentable(Source) ||
      Device->DxgiCallbacks == NULL ||
      Device->DxgiCallbacks->pfnPresentCb == NULL ||
      Device->KernelContext == NULL) {
    const ADMISSION_UMD_RESOURCE *resource=Device?Source:NULL;
    const ADMISSION_UMD_DIRECT_FLIP_RESOURCE *flip=
        resource?&resource->DirectFlip:NULL;
    const ADMISSION_ALLOCATION_DESCRIPTION *allocation=
        flip?&flip->Allocation:NULL;
    UINT mask=(Device!=NULL) |
        ((UINT)(resource!=NULL)<<1) |
        ((UINT)(resource && resource->Magic==ADMISSION_UMD_RESOURCE_MAGIC)<<2) |
        ((UINT)(resource && resource->KernelAllocation!=0u)<<3) |
        ((UINT)(flip && flip->Magic==ADMISSION_UMD_DIRECT_FLIP_RESOURCE_MAGIC)<<4) |
        ((UINT)(flip && flip->Version==ADMISSION_UMD_DIRECT_FLIP_RESOURCE_VERSION)<<5) |
        ((UINT)(flip && (flip->SegmentId==2u || flip->SegmentId==3u))<<6) |
        ((UINT)(flip && flip->Linear==1u)<<7) |
        ((UINT)(flip && flip->Reserved==0u)<<8) |
        ((UINT)(allocation && AdmissionAllocationDescriptionValid(allocation))<<9) |
        ((UINT)(allocation && allocation->Width==2560u && allocation->Height==1600u)<<10) |
        ((UINT)(allocation && allocation->Pitch==10240u &&
                allocation->BytesPerPixel==4u && allocation->Size==0xfa0000ULL)<<11) |
        ((UINT)(allocation && allocation->CpuVisible==0u)<<12) |
        ((UINT)(allocation &&
            ((allocation->Format==(UINT)D3DDDIFMT_A8R8G8B8 && flip->Displayable==1u) ||
             (allocation->Format==(UINT)D3DDDIFMT_A8B8G8R8 && flip->Displayable==0u)))<<13) |
        ((UINT)(Device && Device->DxgiCallbacks &&
                Device->DxgiCallbacks->pfnPresentCb)<<14) |
        ((UINT)(Device && Device->KernelContext)<<15);
    UINT guard[14]={mask,resource?(UINT)resource->KernelAllocation:0u,
        flip?flip->Magic:0u,flip?flip->Version:0u,
        flip?flip->SegmentId:0u,flip?flip->Linear:0u,
        flip?flip->Displayable:0u,allocation?allocation->Format:0u,
        allocation?allocation->Width:0u,allocation?allocation->Height:0u,
        allocation?allocation->Pitch:0u,allocation?(UINT)allocation->Size:0u,
        (UINT)(ULONG_PTR)DxgiContext,
        (UINT)((ULONGLONG)(ULONG_PTR)DxgiContext>>32)};
    AdmissionUmdPresentMeasure(AdmissionUmdMeasurePresentGuard,E_INVALIDARG,
                               guard,ARRAYSIZE(guard));
    AdmissionUmdPresentMeasure(AdmissionUmdMeasurePresentCallbackReturn,E_INVALIDARG,NULL,0u);
    return E_INVALIDARG;
  }
  ZeroMemory(&present, sizeof(present));
  present.hSrcAllocation = Source->KernelAllocation;
  if (Destination != NULL) /* GDI-2: dxgkrnl copies into it */
    present.hDstAllocation = Destination->KernelAllocation;
  present.pDXGIContext = DxgiContext;
  present.hContext = Device->KernelContext;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  ULONGLONG canonicalVa = AdmissionUmdGpuvaFrameArm(Device,
      Source->KernelAllocation, 0ULL);
  static volatile LONG presentReceipts;
  LONG ordinal = InterlockedIncrement(&presentReceipts);
  UINT ticket[16] = {(UINT)ordinal, (UINT)present.hSrcAllocation,
      (UINT)(ULONG_PTR)present.hContext,
      (UINT)((ULONGLONG)(ULONG_PTR)present.hContext >> 32),
      (UINT)canonicalVa, (UINT)(canonicalVa >> 32),
      (UINT)Device->FrameSubmittedFence,
      (UINT)(Device->FrameSubmittedFence >> 32),
      (UINT)Device->FrameCompletedFence,
      (UINT)(Device->FrameCompletedFence >> 32),
      (UINT)Device->FrameSubmitStatus,
      (UINT)Device->NextRenderFence,
      (UINT)(ULONG_PTR)present.pDXGIContext,
      (UINT)((ULONGLONG)(ULONG_PTR)present.pDXGIContext >> 32),
      (UINT)Device->DrawTerminal, (UINT)Device->RenderSyncObject};
  if (ordinal <= 16)
    AdmissionUmdDiagnostic("measure-present-before", S_OK, ticket,
                           ARRAYSIZE(ticket));
  if (ordinal <= 16) {
    UINT primary[6] = {(UINT)ordinal, (UINT)present.hSrcAllocation,
        Source->WrittenPrimary ? 1u : 0u, (UINT)canonicalVa,
        (UINT)(canonicalVa >> 32), (UINT)Device->FrameSubmittedFence};
    AdmissionUmdDiagnostic("measure-present-primary", S_OK, primary,
                           ARRAYSIZE(primary));
  }
#endif
  AdmissionUmdPresentMeasure(AdmissionUmdMeasurePresentCallbackEnter,S_OK,NULL,0u);
  HRESULT result=Device->DxgiCallbacks->pfnPresentCb(
      Device->RuntimeDevice.handle, &present);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (ordinal <= 16)
    AdmissionUmdDiagnostic("measure-present-after", result, ticket,
                           ARRAYSIZE(ticket));
#endif
  UINT values[4]={(UINT)present.hSrcAllocation,
      (UINT)(ULONG_PTR)present.hContext,
      (UINT)(ULONG_PTR)present.pDXGIContext,
      (UINT)((ULONGLONG)(ULONG_PTR)present.pDXGIContext>>32)};
  AdmissionUmdDiagnostic("present-callback",result,values,ARRAYSIZE(values));
  AdmissionUmdPresentMeasure(AdmissionUmdMeasurePresentCallbackReturn,result,
                             values,ARRAYSIZE(values));
  return result;
}

static HRESULT APIENTRY AdmissionUmdPresent(DXGI_DDI_ARG_PRESENT *Args) {
  ADMISSION_UMD_DEVICE *device;
  ADMISSION_UMD_RESOURCE *source;
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureLegacyPresentEntry,S_OK,NULL,0u);
  if (Args == NULL) return E_INVALIDARG;
  UINT values[4]={(UINT)Args->Flags.Value,(UINT)Args->FlipInterval,
      (UINT)Args->SrcSubResourceIndex,(UINT)(ULONG_PTR)Args->hDstResource};
  AdmissionUmdDiagnostic("present-entry",S_OK,values,ARRAYSIZE(values));
  if (Args->hDstResource != 0u ||
      Args->SrcSubResourceIndex != 0u ||
      (Args->Flags.Value != 0x1u && Args->Flags.Value != 0x2u) ||
      (Args->FlipInterval != DXGI_DDI_FLIP_INTERVAL_IMMEDIATE &&
       Args->FlipInterval != DXGI_DDI_FLIP_INTERVAL_ONE))
    return E_INVALIDARG;
  device = AdmissionUmdDeviceFromDxgi(Args->hDevice);
  source = AdmissionUmdResourceFromDxgi(Args->hSurfaceToPresent);
  return AdmissionUmdSubmitPresent(device, source, NULL, Args->pDXGIContext);
}

static HRESULT APIENTRY AdmissionUmdPresent1(DXGI_DDI_ARG_PRESENT1 *Args) {
  ADMISSION_UMD_DEVICE *device;
  ADMISSION_UMD_RESOURCE *source;
  AdmissionUmdPresentMeasure(AdmissionUmdMeasureLegacyPresent1Entry,S_OK,NULL,0u);
  if (Args == NULL || Args->hDstResource != 0u ||
      Args->SurfacesToPresent != 1u || Args->phSurfacesToPresent == NULL ||
      Args->phSurfacesToPresent[0].SubResourceIndex != 0u ||
      (Args->Flags.Value != 0x1u && Args->Flags.Value != 0x2u) ||
      (Args->FlipInterval != DXGI_DDI_FLIP_INTERVAL_IMMEDIATE &&
       Args->FlipInterval != DXGI_DDI_FLIP_INTERVAL_ONE) ||
      Args->Reserved != 0u || Args->DirtyRects != 0u)
    return E_INVALIDARG;
  device = AdmissionUmdDeviceFromDxgi(Args->hDevice);
  source = AdmissionUmdResourceFromDxgi(
      Args->phSurfacesToPresent[0].hSurface);
  return AdmissionUmdSubmitPresent(device, source, NULL, Args->pDXGIContext);
}

HRESULT APIENTRY AdmissionUmdSetDisplayMode(
    DXGI_DDI_ARG_SETDISPLAYMODE *Args) {
  ADMISSION_UMD_DEVICE *device;
  ADMISSION_UMD_RESOURCE *resource;
  D3DDDICB_SETDISPLAYMODE setMode;
  if (Args == NULL || Args->SubResourceIndex != 0u)
    return E_INVALIDARG;
  device = AdmissionUmdDeviceFromDxgi(Args->hDevice);
  resource = AdmissionUmdResourceFromDxgi(Args->hResource);
  if (device == NULL || !AdmissionUmdResourceIsModePrimary(resource) ||
      device->KernelCallbacks == NULL ||
      device->KernelCallbacks->pfnSetDisplayModeCb == NULL) {
    /* {allocation, storage format, width, height} of the refused primary */
    UINT refused[4] = {0u, 0u, 0u, 0u};
    if (resource != NULL) {
      refused[0] = (UINT)resource->KernelAllocation;
      refused[1] = resource->DirectFlip.Allocation.Format;
      refused[2] = resource->DirectFlip.Allocation.Width;
      refused[3] = resource->DirectFlip.Allocation.Height;
    }
    AdmissionUmdDiagnostic("reject-dxgi-set-display-mode", E_INVALIDARG,
                           refused, ARRAYSIZE(refused));
    return E_INVALIDARG;
  }
  ZeroMemory(&setMode, sizeof(setMode));
  setMode.hPrimaryAllocation = resource->KernelAllocation;
  {
    /* EXP2356: DWM's single-plane MPO present of a fresh primary fails in
     * the runtime callback (E_INVALIDARG); whether DXGI set that primary's
     * mode first is the discriminator. {primary allocation, callback
     * HRESULT, PrivateDriverFormatAttribute out}. "measure-": DWM's session
     * trace is refusals-only. */
    HRESULT result;
    /* PL-1b receipt-only: the hDevice actually passed to the callback. */
    HANDLE kernelDevice = device->RuntimeDevice.handle;
    AdmissionUmdCxxSiteFlush();
    result = device->KernelCallbacks->pfnSetDisplayModeCb(kernelDevice,
                                                          &setMode);
    /* {allocation, HRESULT, PrivateDriverFormatAttribute out,
     * AdmissionUmdDeviceIds[4] (EXP2360), callback hDevice low/high}. */
    UINT values[9] = {(UINT)setMode.hPrimaryAllocation, (UINT)result,
        setMode.PrivateDriverFormatAttribute};
    AdmissionUmdDeviceIds(device, &values[3]); /* EXP2360 */
    values[7] = (UINT)(ULONG_PTR)kernelDevice;
    values[8] = (UINT)((((ULONG_PTR)kernelDevice) >> 16) >> 16);
    AdmissionUmdDiagnostic("measure-dxgi-set-display-mode", result, values,
                           ARRAYSIZE(values));
    {
      /* PL-1b/PL-1c: after the callback returned, a retained primary of
       * another allocation is superseded (kept, no deallocation: EXP2402
       * released it here, EXP2403 released the oldest superseded one past a
       * bound, and every live release was followed by a hide of the source).
       * Nothing is released before device destroy (path 4). */
      void *retainedBefore = device->PrimaryRetention.Retained;
      UINT retainedAllocation =
          (UINT)device->PrimaryRetention.RetainedAllocation;
      (void)AdmissionUmdRetentionSetDisplayMode(
          &device->PrimaryRetention,
          (unsigned int)setMode.hPrimaryAllocation, SUCCEEDED(result));
      if (retainedBefore != NULL && device->PrimaryRetention.Retained == NULL)
        AdmissionUmdRetentionReceipt(device, retainedAllocation, 3u, S_OK);
    }
    return result;
  }
}

static HRESULT APIENTRY AdmissionUmdRotateResourceIdentities(
    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *Args) {
  ADMISSION_UMD_DEVICE *device;
  ADMISSION_UMD_RESOURCE *first;
  UINT index;
  if (Args == NULL || Args->Resources < 2u || Args->pResources == NULL)
    return E_INVALIDARG;
  device = AdmissionUmdDeviceFromDxgi(Args->hDevice);
  first = AdmissionUmdResourceFromDxgi(Args->pResources[0]);
  if (device == NULL || !AdmissionUmdResourceIsExact(first) ||
      first->Retirement == NULL)
    return E_INVALIDARG;
  for (index = 1u; index < Args->Resources; ++index) {
    ADMISSION_UMD_RESOURCE *resource =
        AdmissionUmdResourceFromDxgi(Args->pResources[index]);
    if (resource == NULL || resource->Retirement == NULL ||
        !AdmissionUmdDirectFlipCompatible(
            &first->DirectFlip, &resource->DirectFlip, 0u,
            (UINT)D3DDDIFMT_A8R8G8B8))
      return E_INVALIDARG;
  }
  for (index = 0u; index + 1u < Args->Resources; ++index)
    AdmissionUmdResourceExchangeIdentity(
        AdmissionUmdResourceFromDxgi(Args->pResources[index]),
        AdmissionUmdResourceFromDxgi(Args->pResources[index + 1u]));
  return S_OK;
}

#undef ADMISSION_UMD_TRACE
