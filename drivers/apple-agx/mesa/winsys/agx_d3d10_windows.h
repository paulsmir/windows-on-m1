#ifndef AGX_D3D10_WINDOWS_H
#define AGX_D3D10_WINDOWS_H

/* Include after the pinned WDK declarations. These are private UMD objects,
 * not a new command ABI or a second renderer. */
struct pipe_context;
struct pipe_resource;
#define AGX_DXGI_STATUS_NOT_RESIDENT ((HRESULT)0x08760875L)
#define AGX_DXGI_STATUS_RESIDENT_IN_SHARED_MEMORY ((HRESULT)0x08760876L)
#ifndef ADMISSION_UMD_PRESENT_MEASURE_KIND_DEFINED
#define ADMISSION_UMD_PRESENT_MEASURE_KIND_DEFINED
typedef enum ADMISSION_UMD_PRESENT_MEASURE_KIND {
  AdmissionUmdMeasureNativeDevice,
  AdmissionUmdMeasureNativePresentEntry,
  AdmissionUmdMeasureNativePresentReturn,
  AdmissionUmdMeasureNativeBltEntry,
  AdmissionUmdMeasureNativeBltReturn,
  AdmissionUmdMeasureNativeFlushStage,
  AdmissionUmdMeasureNativeSubmitEntry,
  AdmissionUmdMeasureNativeSubmitReturn,
  AdmissionUmdMeasurePresentCallbackEnter,
  AdmissionUmdMeasurePresentCallbackReturn,
  AdmissionUmdMeasureLegacyPresentEntry,
  AdmissionUmdMeasureLegacyPresent1Entry,
  AdmissionUmdMeasureNativeContextFlush,
  AdmissionUmdMeasureNativeFlushStatus,
  AdmissionUmdMeasurePresentGuard,
  AdmissionUmdMeasureCount
} ADMISSION_UMD_PRESENT_MEASURE_KIND;
#endif
typedef struct AGX_D3D10_WINDOWS_ADAPTER AGX_D3D10_WINDOWS_ADAPTER;
typedef struct AGX_D3D10_WINDOWS_DEVICE AGX_D3D10_WINDOWS_DEVICE;
typedef struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE;
#ifdef __cplusplus
extern "C" {
#endif
VOID AgxD3d10WindowsDiagnostic(PCSTR Stage, HRESULT Status,
                              const UINT *Values, UINT Count);
VOID AgxD3d10WindowsPresentMeasure(UINT Kind, HRESULT Status,
                                  const UINT *Values, UINT Count);
VOID AgxD3d10WindowsDiagnosticSetError(
    PCSTR Function, UINT Line, HRESULT Status);
BOOL AgxD3d10WindowsDiagnosticRefusal(HRESULT Status);
VOID AgxD3d10WindowsDiagnosticState(AGX_D3D10_WINDOWS_DEVICE *, PCSTR Stage);
VOID AgxD3d10WindowsDiagnosticResource(
    PCSTR Stage, const D3D10DDIARG_CREATERESOURCE *Resource);
VOID AgxD3d10WindowsDiagnosticBufferUsage(
    const D3D10DDIARG_CREATERESOURCE *Resource);
HRESULT AgxD3d10WindowsOpenAdapter(const D3D10DDIARG_OPENADAPTER *Args,
                                  AGX_D3D10_WINDOWS_ADAPTER **Adapter);
HRESULT AgxD3d10WindowsCloseAdapter(AGX_D3D10_WINDOWS_ADAPTER **Adapter);
HRESULT AgxD3d10WindowsCreateDevice(AGX_D3D10_WINDOWS_ADAPTER *Adapter,
                                   const D3D10DDIARG_CREATEDEVICE *Args,
                                   AGX_D3D10_WINDOWS_DEVICE **Device);
/* Busy leaves the owner reachable from Adapter. Terminal Windows cleanup
 * errors follow the shared runtime's error-callback policy. */
HRESULT AgxD3d10WindowsCloseDevice(AGX_D3D10_WINDOWS_DEVICE **Device);
/* Void-DDI teardown: consumes the owner synchronously on success. On terminal
 * failure it disables callbacks and records CPU-only obligations on Adapter;
 * no retryable Device token survives the invocation. */
HRESULT AgxD3d10WindowsDestroyDeviceDdi(AGX_D3D10_WINDOWS_DEVICE **Device,
                                       BOOL *Consumed);
struct pipe_context *AgxD3d10WindowsContext(AGX_D3D10_WINDOWS_DEVICE *Device);
struct pipe_surface;
union pipe_color_union;
/* Clears one rectangle of a render-target view (Asahi has no
 * clear_render_target); returns 0 when it cannot. */
int AgxD3d10WindowsClearRenderTargetRect(
    struct pipe_context *Pipe, struct pipe_surface *Surface,
    const union pipe_color_union *Color, UINT X, UINT Y, UINT Width,
    UINT Height);
/* the same for the depth of a depth-stencil view; a stencil keeps its values */
int AgxD3d10WindowsClearDepthRect(
    struct pipe_context *Pipe, struct pipe_surface *Surface, double Depth,
    UINT X, UINT Y, UINT Width, UINT Height);
BOOL AgxD3d10WindowsIdentity(AGX_D3D10_WINDOWS_DEVICE *Device,
                             ULONGLONG *OwnerCookie,
                             ULONG *DeviceGeneration);
/* EXP1287 diagnostic switches (environment of the calling process, default
 * off = the EXP1284 answers): the D3D screen's multisampling and the
 * frontend's multisample caps/quality reporting. */
BOOL AgxD3d10WindowsDiagnosticSwitch(const char *Name);
/* EXP3280: B8G8R8X8 views of BGRA8 presentation storage (DWM and X8R8G8B8
 * FLIPEX buffers). On unless APPLE_AGX_D3D_X8_VIEW=0; read once per process. */
BOOL AgxD3d10WindowsX8ViewEnabled(VOID);
/* D3D10/11 multisampling. Default AGX_D3D10_MSAA_DEFAULT: 2x/4x for the cast
 * families of policy 0x20, which rendered exactly in EXP1310/1336/1337 (until
 * then off: the EXP1284 answers). APPLE_AGX_D3D_MSAA_CAPS=0 turns it off.
 * An explicit non-zero mask also receipts every answer (_TRACE): the hex mask
 * APPLE_AGX_D3D_MSAA_CAPS selects a multisample reporting policy by cast
 * family (agx_d3d10_windows.cpp; EXP1288 measured the runtime's rule) --
 * 0x10 BGRA8/BGRX8/D24S8/D32S8, 0x20 also RGBA8/RGBA16/R32/R16; 0x02 one
 * quality level at sample count 1 for every format; 0x80 (with a family bit,
 * e.g. A0) leaves MULTISAMPLE_LOAD to the BGRA8/BGRX8 formats only. The
 * Check* answers are receipted as (measure-msaa-check: kind 1 caps / 2 levels,
 * format, sample count, answer). MsaaFormat: the format answers 2x/4x
 * levels; MsaaRenderTarget: it answers MULTISAMPLE_RENDERTARGET; MsaaLoad:
 * it answers MULTISAMPLE_LOAD (Texture2DMS views). */
#define AGX_D3D10_MSAA_DEFAULT 0x20u
#define AGX_D3D10_MSAA_NO_LOAD 0x80u
#define AGX_D3D10_MSAA_TRACE 0x100u
UINT AgxD3d10WindowsMsaaProbe(VOID);
BOOL AgxD3d10WindowsMsaaFormat(DXGI_FORMAT Format, UINT Probe);
BOOL AgxD3d10WindowsMsaaRenderTarget(DXGI_FORMAT Format, UINT Probe);
BOOL AgxD3d10WindowsMsaaLoad(DXGI_FORMAT Format, UINT Probe);
/* D3D-G10a: the DXGI cast family of Format (its typeless parent; a parent
 * names itself), DXGI_FORMAT_UNKNOWN for a format without one; ReadOnly is
 * set for members that cannot be render or depth targets. */
DXGI_FORMAT AgxD3d10WindowsCastParent(DXGI_FORMAT Format, UINT *ReadOnly);
VOID AgxD3d10WindowsMsaaReceipt(UINT Kind, UINT Format, UINT SampleCount,
                                UINT Answer);
HRESULT AgxD3d10WindowsFlushStatus(AGX_D3D10_WINDOWS_DEVICE *Device);
HRESULT AgxD3d10WindowsFlushDeferredResources(AGX_D3D10_WINDOWS_DEVICE *Device);
HRESULT AgxD3d10WindowsFlushRetire(AGX_D3D10_WINDOWS_DEVICE *Device);
HRESULT AgxD3d10WindowsTryFlushRetire(AGX_D3D10_WINDOWS_DEVICE *Device);
/* A DONOTWAIT map after TryFlushRetire: WASSTILLDRAWING when the kernel is too
 * busy to hand the GPU's result to the CPU, S_OK otherwise. */
HRESULT AgxD3d10WindowsTryMapReady(AGX_D3D10_WINDOWS_DEVICE *Device,
    struct pipe_resource *Resource);
HRESULT AgxD3d10WindowsQuerySignal(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG *Fence);
HRESULT AgxD3d10WindowsQueryPoll(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG Fence,
    BOOL *Completed);
HRESULT AgxD3d10WindowsQueryConsume(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG Fence);
HRESULT AgxD3d10WindowsQueryDetach(AGX_D3D10_WINDOWS_DEVICE *Device,
    ULONGLONG OwnerCookie, ULONG DeviceGeneration, ULONG Issue, ULONG Fence);
HRESULT AgxD3d10WindowsQueryCollect(AGX_D3D10_WINDOWS_DEVICE *Device);
HRESULT AgxD3d10WindowsPresentationOpen(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource);
HRESULT AgxD3d10WindowsPresentationCreate(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource);
/* The same for a shared NV12, P010 or P016 texture (umd_planar_share.h),
 * which the two functions above refuse: its caller must know that the resource
 * is two textures. Create ignores the bind flags of the description. */
BOOL AgxD3d10WindowsPlanarFormat(DXGI_FORMAT Format);
/* Whether a shared planar texture of this size can be created and opened. */
BOOL AgxD3d10WindowsPlanarShareable(AGX_D3D10_WINDOWS_DEVICE *,
    DXGI_FORMAT Format,UINT Width,UINT Height);
/* The DXGI_FORMAT when the creator shared a planar texture, else UNKNOWN. */
DXGI_FORMAT AgxD3d10WindowsPlanarOpened(const D3D10DDIARG_OPENRESOURCE *);
HRESULT AgxD3d10WindowsPlanarOpen(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D10DDIARG_OPENRESOURCE *OpenResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource);
HRESULT AgxD3d10WindowsPlanarCreate(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    const D3D11DDIARG_CREATERESOURCE *CreateResource,
    D3D10DDI_HRTRESOURCE RuntimeResource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource);
/* Plane 0 or 1 of such a resource, held by it; NULL for every other one. */
struct pipe_resource *AgxD3d10WindowsPlanarPlane(
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource, UINT Plane);
HRESULT AgxD3d10WindowsPresentationDestroy(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resource);
HRESULT AgxD3d10WindowsPresentationSubmit(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource,
    PVOID DxgiContext);
/* GDI-2: the KMD's Wom1GdiAccel is effective. */
BOOL AgxD3d10WindowsKernelGdiAccel(AGX_D3D10_WINDOWS_DEVICE *Device);
/* GDI-2: a blt present into Destination, a window's shared surface. */
HRESULT AgxD3d10WindowsPresentationSubmitTo(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Destination,
    PVOID DxgiContext);
HRESULT AgxD3d10WindowsPresentationSubmitSurfaces(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *const *Resources,
    UINT Count, PVOID DxgiContext);
/* S2: TRUE only when the adapter private data carries
 * AGX_WIN32_DEVICE_FEATURE_MPO_TWO_PLANES and VidPnSourceId is 0
 * (agx_dxgi_mpo.h). */
BOOL AgxD3d10WindowsKernelMpoTwoPlanes(AGX_D3D10_WINDOWS_DEVICE *Device,
                                       UINT VidPnSourceId);
/* STRETCH-1: TRUE only when the two-plane predicate holds and the adapter
 * private data also carries AGX_WIN32_DEVICE_FEATURE_MPO_STRETCH. */
BOOL AgxD3d10WindowsKernelMpoStretch(AGX_D3D10_WINDOWS_DEVICE *Device,
                                     UINT VidPnSourceId);
/* S2: flush, then one pfnPresentMultiplaneOverlayCb with Resources[i] as
 * plane i (Planes: the neutral planes, AgxDxgiMpoCheckPlanes must accept
 * them). */
struct _AGX_DXGI_MPO_PLANE;
HRESULT AgxD3d10WindowsPresentationSubmitPlanes(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *const *Resources,
    const struct _AGX_DXGI_MPO_PLANE *Planes, UINT Count, PVOID DxgiContext);
HRESULT AgxD3d10WindowsPresentationSetDisplayMode(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource);
struct pipe_resource *AgxD3d10WindowsPresentationPipeResource(
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource);
/* A 2x/4x back buffer (its PipeResource is the multisampled texture). */
BOOL AgxD3d10WindowsPresentationMultisampled(
    const AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource);
/* The DXGI_FORMAT the shared resource was created with (an opened resource
 * learns it from the creator's resource data). */
UINT AgxD3d10WindowsPresentationFormat(
    const AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Resource);
/* *Moved: the identities were exchanged, which a failure does not exclude. */
HRESULT AgxD3d10WindowsPresentationRotate(
    AGX_D3D10_WINDOWS_DEVICE *Device,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE **Resources,
    UINT Count, BOOL *Moved);
HRESULT AgxD3d10WindowsSetResourcePriority(
    AGX_D3D10_WINDOWS_DEVICE *,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *, struct pipe_resource *, UINT);
HRESULT AgxD3d10WindowsQueryResourceResidency(
    AGX_D3D10_WINDOWS_DEVICE *,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *, struct pipe_resource *,
    DXGI_DDI_RESIDENCY *);
/* One DXGI Blt rectangle in texels of subresource 0: Left/Top is the
 * upper-left corner, Right/Bottom the lower-right corner (exclusive), as in
 * DXGI_DDI_ARG_BLT (Dst*) and DXGI_DDI_ARG_BLT1 (Src*). */
typedef struct _AGX_D3D10_WINDOWS_BLT_RECT {
  UINT Left;
  UINT Top;
  UINT Right;
  UINT Bottom;
} AGX_D3D10_WINDOWS_BLT_RECT;
/* Copies SourceRect of Source to DestinationRect of Destination. A NULL
 * rectangle is the whole subresource. Each rectangle must be non-empty and
 * inside its own resource; E_INVALIDARG otherwise. Rectangles of different
 * size are scaled with a bilinear filter. */
HRESULT AgxD3d10WindowsPresentationBlt(
    AGX_D3D10_WINDOWS_DEVICE *,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Destination,
    const AGX_D3D10_WINDOWS_BLT_RECT *DestinationRect,
    AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *Source,
    const AGX_D3D10_WINDOWS_BLT_RECT *SourceRect);
#if defined(ADMISSION_UMD_PIPE_FACTORY_TEST)
struct _ADMISSION_UMD_DEVICE;
struct _ADMISSION_UMD_DEVICE *AgxD3d10WindowsRuntimeForTest(AGX_D3D10_WINDOWS_DEVICE *);
void *AgxD3d10WindowsOwnerForTest(AGX_D3D10_WINDOWS_DEVICE *);
typedef struct _AGX_D3D10_WINDOWS_TERMINAL_RECEIPT {
  ULONG Count,ActiveBuffers,NativeContexts,LiveBos,QueryMarkers,Quiesced;
  BOOL CallbacksCleared;
} AGX_D3D10_WINDOWS_TERMINAL_RECEIPT;
BOOL AgxD3d10WindowsTerminalReceiptForTest(AGX_D3D10_WINDOWS_ADAPTER *,
    AGX_D3D10_WINDOWS_TERMINAL_RECEIPT *);
#endif
#ifdef __cplusplus
}
/* Stack-scoped observer: nested helper errors retain the originating DDI's
 * arguments. No callback replacement, allocation, or graphics state change. */
class AgxD3d10RefusalScope {
 public:
  static thread_local AgxD3d10RefusalScope *Current;
  PCSTR Name;
  const UINT *Values;
  UINT Count;
  bool Emitted;
  AgxD3d10RefusalScope *Previous;
  AgxD3d10RefusalScope(PCSTR name,const UINT *values,UINT count)
    : Name(name),Values(values),Count(count),Emitted(false),Previous(Current) {
    Current=this;
  }
  ~AgxD3d10RefusalScope() { Current=Previous; }
  AgxD3d10RefusalScope(const AgxD3d10RefusalScope &)=delete;
  AgxD3d10RefusalScope &operator=(const AgxD3d10RefusalScope &)=delete;
};
#endif
#endif
