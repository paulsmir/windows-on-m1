#ifndef APPLE_AGX_RENDER_ALLOCATION_H
#define APPLE_AGX_RENDER_ALLOCATION_H

#define ADMISSION_ALLOCATION_MAGIC 0x414d4152u /* "RAMA" */
#define ADMISSION_ALLOCATION_VERSION 1u
#define ADMISSION_ALLOCATION_OBJECT_MAGIC 0x4f4d4152u /* "RAMO" */
#define ADMISSION_ALLOCATION_ALIGNMENT 0x10000ULL

/* PITCH-1 (investigation/analysis/PITCH-1-aligned-display-pitch.md): the
 * row pitch of a linear allocation.  The display class -- a GPU-only 32-bpp
 * GDI surface texture, the only class the KMD marks ScanoutCapable -- gets
 * a pitch that is a multiple of 64 bytes, the stride rule of the scanout
 * broker (m1n1 hv_agx_scanout_broker.c layer_validate), of DCP (Asahi
 * plane.c: linear pitches 64-byte aligned) and of the Check3 table
 * (mpo_contract.h ADMISSION_MPO_STRIDE_ALIGNMENT).  Every other allocation
 * keeps the 16-byte pitch (Asahi AIL's minimum linear stride).  No other
 * site computes a pitch: create, open, the Asahi import, the plane input
 * and the broker record all take Description->Pitch. */
#define ADMISSION_ALLOCATION_PITCH_ALIGNMENT 16u
#define ADMISSION_ALLOCATION_DISPLAY_PITCH_ALIGNMENT 64u
/* D3DKMDT_GDISURFACE_TEXTURE (d3dkmdt.h); allocation_windows.c C_ASSERTs it. */
#define ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE 1u
/* D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE, _LOOKUPTABLE (C_ASSERTed there). */
#define ADMISSION_ALLOCATION_TYPE_GDI_STAGING_CPUVISIBLE 2u
#define ADMISSION_ALLOCATION_TYPE_GDI_LOOKUPTABLE 4u
/* D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE: the surface dxgkrnl creates for
 * a redirected (blt-model) present, copies the back buffer into through
 * DxgkDdiPresent and locks for win32k. It is not a GDI surface, so its Type
 * lies outside D3DKMDT_GDISURFACETYPE (1..8): the KMD places it by this value
 * where the GPU maps it, never with the CDD's section-backed surfaces. */
#define ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING 0x100u
/* d3dukmdt.h D3DDDIFMT_*; allocation_windows.c C_ASSERTs them. */
#define ADMISSION_ALLOCATION_FORMAT_A8R8G8B8 21u
#define ADMISSION_ALLOCATION_FORMAT_X8R8G8B8 22u
#define ADMISSION_ALLOCATION_FORMAT_A8B8G8R8 32u
#define ADMISSION_ALLOCATION_FORMAT_X8B8G8R8 33u
#define ADMISSION_ALLOCATION_FORMAT_A8 28u

typedef struct _ADMISSION_ALLOCATION_DESCRIPTION {
  unsigned int Magic;
  unsigned int Version;
  unsigned int Type;
  unsigned int Format;
  unsigned int Width;
  unsigned int Height;
  unsigned int Pitch;
  unsigned int BytesPerPixel;
  unsigned long long Size;
  unsigned int CpuVisible;
  unsigned int Reserved;
} ADMISSION_ALLOCATION_DESCRIPTION;

/* Per-resource data survives a shared OpenResource independently of each
 * allocation's placement description. Never infer displayability from BGRA.
 * Version 3 (EXP1327): Format is the DXGI_FORMAT the resource was created
 * with, since D3D10DDIARG_OPENRESOURCE carries none and several DXGI formats
 * share one storage format (A8_UNORM is stored as RGBA8); the KMD treats it
 * as opaque. */
#define ADMISSION_PRESENT_RESOURCE_MAGIC 0x52505241u
/* Version 4 marks converted presentation storage. The D3D11 consumer still
 * accepts v3; D3D12 open requires v4 because v3 cannot distinguish a resolved
 * display allocation from the original multisampled or converted texture. */
#define ADMISSION_PRESENT_RESOURCE_VERSION 4u
#define ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY 1u
/* Auxiliary presentation storage is not the original D3D12 resource.
 * D3D11/DWM can still consume it as the described linear display surface. */
#define ADMISSION_PRESENT_RESOURCE_CONVERTED 2u
/* D1 (EXP3282): place this GPU-only surface in the KMD-populated pool
 * (segment 3), not in segment 2, the fixed 384 MiB reserve that also holds
 * the scan-out surfaces of every process. The D3D12 owner sets it for a
 * render target whose heap the runtime did not mark D3D12DDI_HEAP_FLAG_PRIMARY:
 * never by size, format or name. Such a surface is linear and shareable as
 * before, but never scanned out. A v4 flag; a written primary has none. */
#define ADMISSION_PRESENT_RESOURCE_POOL 4u
/* A GDI surface (D3DKMDT_STANDARDALLOCATION_GDISURFACE) the KMD described
 * itself with Wom1GdiAccel=1. Its creation data has no other way to tell a
 * window's GDI texture from the shared primary: both are Type 1. A v4 flag;
 * never a written primary, never converted. */
#define ADMISSION_PRESENT_RESOURCE_GDI 8u
/* Converted storage whose original is a half-float texture: its linear values
 * are stored here as sRGB-encoded 8-bit pixels. Only for such a source is the
 * conversion a LinearToSrgb present asks for already done. A v4 flag, always
 * with CONVERTED. */
#define ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED 16u
typedef struct _ADMISSION_PRESENT_RESOURCE_DATA {
  unsigned int Magic, Version, Bytes, Flags, Format;
  /* DXGI_DDI_PRIMARY_DESC.ModeDesc.RefreshRate of a primary; 0/0 otherwise. */
  unsigned int RefreshNumerator, RefreshDenominator;
} ADMISSION_PRESENT_RESOURCE_DATA;
/* Whether a description is the present staging surface the KMD itself
 * describes: CPU visible, 32 bpp, X8R8G8B8 (win32k reads it as a 32-bpp DIB
 * and dxgkrnl's creation data names no format). */
int AdmissionAllocationPresentStaging(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description);
int AdmissionPresentResourceDataValid(
    const ADMISSION_PRESENT_RESOURCE_DATA *Data);
/* The resource data of a GDI surface, and the description made ready for
 * the openers: Size rounded up to 128 bytes, the cache line to which the
 * Mesa layout of a linear texture is padded (Pitch does not change). The
 * surfaces the CPU never sees ask for the pool, not for the scan-out reserve.
 * 0: no GDI surface type (1..4), or a format this driver has no
 * DXGI_FORMAT for. */
int AdmissionGdiSurfaceResource(ADMISSION_ALLOCATION_DESCRIPTION *Description,
                                ADMISSION_PRESENT_RESOURCE_DATA *Data);
/* The DxgkDdiDescribeAllocation RefreshRate: the created-with rate, or 0/1. */
void AdmissionPresentResourceRefreshRate(
    const ADMISSION_PRESENT_RESOURCE_DATA *Data, unsigned int *Numerator,
    unsigned int *Denominator);

typedef struct _ADMISSION_ALLOCATION_OBJECT {
  unsigned int Magic;
  unsigned int OpenCount;
  ADMISSION_ALLOCATION_DESCRIPTION Description;
} ADMISSION_ALLOCATION_OBJECT;

/* 1 when an allocation of this type can become a scan-out plane class. */
int AdmissionAllocationDisplayClass(unsigned int Type,
                                    unsigned int BytesPerPixel,
                                    unsigned int CpuVisible);
/* The row-pitch alignment of that allocation class (64 or 16). */
unsigned int AdmissionAllocationPitchAlignment(unsigned int Type,
                                               unsigned int BytesPerPixel,
                                               unsigned int CpuVisible);
/* The smallest pitch of the class alignment holding Width * BytesPerPixel;
 * 0 on a zero width or byte count, or a pitch beyond 32 bits. */
int AdmissionAllocationPitch(unsigned int Width, unsigned int BytesPerPixel,
                             unsigned int Type, unsigned int CpuVisible,
                             unsigned int *Pitch);
/* PITCH-2: one size limit for a presentation surface (a linear 32-bpp
 * texture that D3D11, D3D12 or the GL ICD creates and that another process
 * may open).  Create and every open path call the same check, so anything
 * create accepts, open accepts:
 *  - extent 1..ADMISSION_PRESENTATION_MAX_EXTENT on each axis (the create
 *    limit of umd.c AdmissionUmdDescribePrimary);
 *  - Size no larger than the allocator's largest presentation description
 *    (AdmissionPresentationMaximumBytes: 8192 x 8192 at the display pitch,
 *    padded to the 128-byte AIL cache line) and no larger than the General
 *    class MaximumBytes the KMD reports (lifecycle.c QueryAdapterInfo,
 *    AdmissionGeneralMaximumBytes), the limit under which the render side
 *    can adopt the allocation (umd_win32_screen.c
 *    AdmissionUmdScreenAdoptAllocation).
 * The KMD CreateAllocation / OpenAllocation impose no further size limit on a
 * plain description (DescriptionValid and the 64 KiB rounding only). */
#define ADMISSION_PRESENTATION_MAX_EXTENT 8192u
#define ADMISSION_PRESENTATION_SIZE_OK 0u
#define ADMISSION_PRESENTATION_SIZE_EXTENT 1u
#define ADMISSION_PRESENTATION_SIZE_BYTES 2u
unsigned long long AdmissionPresentationMaximumBytes(void);
/* ADMISSION_PRESENTATION_SIZE_OK, or the first violated rule. */
unsigned int AdmissionPresentationSizeCheck(unsigned int Width,
                                            unsigned int Height,
                                            unsigned long long Size,
                                            unsigned long long ClassMaximumBytes);
int AdmissionAllocationDescribe(unsigned int Width, unsigned int Height,
                                unsigned int BytesPerPixel,
                                unsigned int Type, unsigned int Format,
                                unsigned int CpuVisible,
                                ADMISSION_ALLOCATION_DESCRIPTION *Description);
int AdmissionAllocationDescriptionValid(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description);
int AdmissionAllocationContainsView(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description,
    unsigned int Width, unsigned int Height, unsigned int Pitch,
    unsigned long long ReferencedBytes);
int AdmissionAllocationAlign64K(unsigned long long Size,
                                unsigned long long *AlignedSize);
unsigned long long AdmissionAllocationPitchAlignedSize(
    unsigned long long Size, unsigned int PitchAlignedSegmentSupported);
int AdmissionAllocationCreate(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description,
    ADMISSION_ALLOCATION_OBJECT *Allocation);
int AdmissionAllocationOpen(ADMISSION_ALLOCATION_OBJECT *Allocation);
int AdmissionAllocationClose(ADMISSION_ALLOCATION_OBJECT *Allocation);
int AdmissionAllocationDestroy(ADMISSION_ALLOCATION_OBJECT *Allocation);

#endif /* APPLE_AGX_RENDER_ALLOCATION_H */
