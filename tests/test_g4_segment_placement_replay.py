"""Run the actual KMD allocation body for G4 and legacy CPU allocations."""

from pathlib import Path
import os
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "drivers/apple-agx/render-admission/src/allocation_windows.c"


def allocation_body():
    source = SOURCE.read_text()
    start = source.index("static NTSTATUS AdmissionCreateAllocationImpl(")
    opening = source.index("{", start)
    depth = 1
    position = opening + 1
    while depth:
        depth += (source[position] == "{") - (source[position] == "}")
        position += 1
    return source[start:position]


SHIM = r"""
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define ADMISSION_GPUVA_G1B_PAGE_PROFILE 0
#define ADMISSION_GPUVA_G1B_ALLOCATION_HINT 0
#define APPLE_AGX_GPUVA_G3_QUALIFICATION 1
#define AppleAgxWin32BufferGpuOnly 0x20u
#define AgxWin32BufferClassGeneral 1u
#define ADMISSION_MEMORY_LOCAL_SEGMENT 2u
#define ADMISSION_LOCAL_SEGMENT_SET 2u
#define ADMISSION_CPU_VISIBLE_SEGMENT_SET 3u
#define ADMISSION_APERTURE_SEGMENT_SET 1u
#define ADMISSION_MEMORY_APERTURE_SEGMENT 1u
#define ADMISSION_MEMORY_POOL_SEGMENT 3u
#define ADMISSION_POOL_SEGMENT_SET 4u
#define ADMISSION_ALLOCATION_ALIGNMENT 0x10000u
#define ADMISSION_POOL_TAG 0u
#define POOL_FLAG_NON_PAGED 0u
#define D3DDDI_ALLOCATIONPRIORITY_NORMAL 0u
#define MAXSIZE_T SIZE_MAX
typedef void *HANDLE;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef unsigned UINT;
typedef unsigned APPLE_AGX_U32;
typedef long NTSTATUS;
enum { STATUS_SUCCESS=0, STATUS_INVALID_PARAMETER=-1,
       STATUS_NOT_SUPPORTED=-2, STATUS_INSUFFICIENT_RESOURCES=-3,
       STATUS_NO_MEMORY=-4 };
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DKMDT_GDISURFACE_TEXTURE 1u
typedef struct { unsigned Type, Format; uint64_t Size; unsigned CpuVisible, Reserved,
                 BytesPerPixel; }
    ADMISSION_ALLOCATION_DESCRIPTION;
typedef struct { ADMISSION_ALLOCATION_DESCRIPTION Description; } ALLOCATION_OBJECT;
typedef struct { ALLOCATION_OBJECT Object; unsigned Win32ClassId, Win32Flags;
                 int WrittenPrimary, Presentation, SrgbEncoded, ScanoutCapable, NativeLayout;
                 unsigned PrimaryRefreshNumerator, PrimaryRefreshDenominator;
                 ULONGLONG PoolReserved;
                 ULONGLONG LocalChargeBytes; unsigned LocalChargeSlot;
                 unsigned GdiType, GdiSegment; }
    ADMISSION_ALLOCATION_HANDLE;
#define ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY 1u
#define ADMISSION_PRESENT_RESOURCE_POOL 4u
#define ADMISSION_PRESENT_RESOURCE_GDI 8u
#define ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED 16u
typedef struct { unsigned Magic, Version, Bytes, Flags, Reserved,
                 RefreshNumerator, RefreshDenominator; } ADMISSION_PRESENT_RESOURCE_DATA;
static int replay_resource_valid;
static int AdmissionPresentResourceDataValid(const ADMISSION_PRESENT_RESOURCE_DATA *data) {
  (void)data; return replay_resource_valid;
}
static void AdmissionPresentResourceRefreshRate(const ADMISSION_PRESENT_RESOURCE_DATA *data,
                                                unsigned *numerator, unsigned *denominator) {
  (void)data; *numerator = 0; *denominator = 1;
}
typedef struct { int Memory; void *PhysicalDeviceObject; int SysmemSpill; int SysmemShadow; } ADMISSION_CONTEXT;
/* Scanout capability is an OS/backend boundary, unrelated to BO placement.
 * This fixture exposes only the original BGRA scanout format. */
typedef unsigned D3DDDIFORMAT;
static int AdmissionScanoutFormatSupported(ADMISSION_CONTEXT *context,
                                         D3DDDIFORMAT format) {
  (void)context;
  return format == D3DDDIFMT_A8R8G8B8;
}
typedef struct { unsigned Value, SegmentId0, SegmentId1; } SEGMENT_HINT;
/* M2-f2: production asks pool_windows.c whether segment 3 is mapped. */
typedef struct { void *CpuAddress; uint64_t GuestIpaAddress, GpuVirtualAddress,
                 Bytes; } ADMISSION_SCANOUT_MEMORY_VIEW;
static int replay_pool_present;
/* MP-2 measurement switch: absent */
static ULONGLONG AdmissionLocalPlacementMinBytes(ADMISSION_CONTEXT *context) { (void)context; return 0; }
static int AdmissionMemoryPoolView(const ADMISSION_CONTEXT *context,
                                   ADMISSION_SCANOUT_MEMORY_VIEW *view) {
  (void)context; memset(view, 0, sizeof(*view));
  return replay_pool_present;
}
/* M2-f5: pool_windows.c reserves a segment-3 allocation's pages. */
static int replay_reserve_fail;
static ULONGLONG replay_reserved;
static int AdmissionMemoryPoolReserve(ADMISSION_CONTEXT *context, ULONGLONG bytes) {
  (void)context;
  if (replay_reserve_fail) return 0;
  replay_reserved += bytes;
  return 1;
}
/* D1: what a process may hold in segment 2 (test_local_segment_charge.py). */
static int replay_charge_refuse, replay_charge_calls;
static ULONGLONG replay_charged;
static int AdmissionLocalChargeBegin(ADMISSION_CONTEXT *context,
    ADMISSION_ALLOCATION_HANDLE *allocation, ULONGLONG bytes) {
  (void)context; ++replay_charge_calls;
  if (replay_charge_refuse) return 0;
  replay_charged += bytes;
  allocation->LocalChargeSlot = 7u; allocation->LocalChargeBytes = bytes;
  return 1;
}
static int replay_target_pool, replay_target_fallback;
static void AdmissionLocalChargeTarget(ADMISSION_CONTEXT *context,
    ULONGLONG bytes, int placed) {
  (void)context; assert(bytes);
  if (placed) ++replay_target_pool; else ++replay_target_fallback;
}
/* The staging surface of a redirected present: production tells it by its
 * description (render_allocation.c); here the case says so. */
static int replay_staging;
static unsigned replay_events;
static int AdmissionAllocationPresentStaging(const ADMISSION_ALLOCATION_DESCRIPTION *d) {
  (void)d; return replay_staging;
}
typedef enum { AdmissionPresentStagingCreatedPool, AdmissionPresentStagingCreatedLocal,
               AdmissionPresentStagingCreateRefused } ADMISSION_PRESENT_STAGING_EVENT;
static void AdmissionNotePresentStaging(ADMISSION_CONTEXT *context,
    ADMISSION_PRESENT_STAGING_EVENT event, unsigned reason, NTSTATUS status,
    const unsigned *detail, unsigned count) {
  (void)context; (void)reason; (void)detail; (void)count;
  assert((status >= 0) == (event != AdmissionPresentStagingCreateRefused));
  replay_events += event == AdmissionPresentStagingCreateRefused ? 0x100u : 1u;
}
/* Wom1GdiAccel: the receipt of a created GDI surface. */
typedef enum { AdmissionGdiCreated = 2 } ADMISSION_GDI_EVENT;
static unsigned replay_gdi_created, replay_gdi_type, replay_gdi_segment;
static ULONGLONG replay_gdi_bytes;
static void AdmissionNoteGdiSurface(ADMISSION_CONTEXT *context,
    ADMISSION_GDI_EVENT event, unsigned type, unsigned segment, ULONGLONG bytes,
    NTSTATUS status, const unsigned *detail, unsigned count) {
  (void)context; (void)detail; (void)count;
  assert(event == AdmissionGdiCreated && status == 0);
  ++replay_gdi_created; replay_gdi_type = type; replay_gdi_segment = segment;
  replay_gdi_bytes = bytes;
}
typedef struct { unsigned Value, CpuVisible, AccessedPhysically, Cached; } WDDM_FLAGS;
typedef struct {
  void *pPrivateDriverData;
  unsigned PrivateDriverDataSize;
  union { unsigned Alignment; struct { uint16_t MinimumPageSize,
                                     RecommendedPageSize; }; };
  size_t Size, PitchAlignedSize;
  SEGMENT_HINT HintedBank, PreferredSegment;
  union { unsigned SupportedReadSegmentSet, MmuSet; };
  unsigned SupportedWriteSegmentSet;
  unsigned EvictionSegmentSet;
  void *hAllocation;
  WDDM_FLAGS FlagsWddm2;
  void *pAllocationUsageHint;
  unsigned AllocationPriority;
  struct { unsigned Value; } Flags2;
  unsigned PhysicalAdapterIndex;
} DXGK_ALLOCATIONINFO;
typedef struct {
  unsigned NumAllocations;
  DXGK_ALLOCATIONINFO *pAllocationInfo;
  unsigned PrivateDriverDataSize;
  void *pPrivateDriverData, *hResource;
} DXGKARG_CREATEALLOCATION;
typedef enum { AdmissionWin32TransportSuccess=0 } ADMISSION_WIN32_TRANSPORT_RESULT;
typedef struct {
  unsigned ClassId, CpuVisible;
  uint64_t Size;
} INPUT;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
typedef struct { unsigned Token, ReadMode, AccessedPhysically,
                 PageMode, CloneClass0; } ADMISSION_R105_OVERRIDE;
typedef struct { unsigned Magic, Version, Bytes, ClassId, Flags;
                 unsigned Reserved[2];
                 ADMISSION_ALLOCATION_DESCRIPTION Allocation;
} ADMISSION_WIN32_ALLOCATION_CREATE;
static void AdmissionR105Apply(DXGK_ALLOCATIONINFO *info,
                               const ADMISSION_R105_OVERRIDE *override) {
  (void)info; (void)override;
}
static void AdmissionR105RecordEcho(void *device,
                                    const ADMISSION_R105_OVERRIDE *override,
                                    unsigned class_id, unsigned bits,
                                    const DXGK_ALLOCATIONINFO *info) {
  (void)device; (void)override; (void)class_id; (void)bits; (void)info;
}
static int replay_r105;
static int AdmissionR105ParsePrivate(const void *data, unsigned bytes,
                                     ADMISSION_R105_OVERRIDE *override,
                                     ADMISSION_ALLOCATION_DESCRIPTION *desc,
                                     unsigned *class_id, unsigned *flags,
                                     ADMISSION_WIN32_TRANSPORT_RESULT *result,
                                     ULONGLONG maximum) {
  const INPUT *input = data;
  (void)bytes; (void)override; (void)maximum;
  if (!replay_r105) return 0;
  desc->Size = input->Size; desc->CpuVisible = input->CpuVisible;
  desc->Reserved = 0; *class_id = input->ClassId; *flags = 0;
  *result = AdmissionWin32TransportSuccess;
  return 1;
}
static int AdmissionMemoryReady(int *memory) { return *memory != 0; }
static ADMISSION_WIN32_TRANSPORT_RESULT AdmissionWin32AllocationCreateValidate(
    const void *data, unsigned bytes, ADMISSION_ALLOCATION_DESCRIPTION *desc,
    unsigned *class_id, unsigned *flags) {
  const INPUT *input = data;
  assert(bytes == sizeof(*input));
  desc->Type = D3DKMDT_GDISURFACE_TEXTURE;
  desc->Format = D3DDDIFMT_A8R8G8B8;
  desc->BytesPerPixel = 4u;
  desc->Size = input->Size;
  desc->CpuVisible = input->CpuVisible;
  desc->Reserved = 0;
  *class_id = input->ClassId;
  *flags = 0;
  return AdmissionWin32TransportSuccess;
}
/* M2-f7: production bounds General BOs by segment 3 (render_win32_transport.c). */
static ULONGLONG replay_general_maximum;
static ULONGLONG AdmissionGeneralMaximumBytes(const ADMISSION_CONTEXT *context) {
  (void)context; return replay_general_maximum;
}
static ADMISSION_WIN32_TRANSPORT_RESULT AdmissionWin32AllocationCreateValidateEx(
    const void *data, unsigned bytes, ADMISSION_ALLOCATION_DESCRIPTION *desc,
    unsigned *class_id, unsigned *flags, ULONGLONG maximum) {
  replay_general_maximum = maximum;
  return AdmissionWin32AllocationCreateValidate(data, bytes, desc, class_id, flags);
}
static int AdmissionAllocationAlign64K(uint64_t size, uint64_t *aligned) {
  *aligned = (size + 0xffffu) & ~0xffffULL;
  return size && *aligned;
}
static uint64_t AdmissionAllocationPitchAlignedSize(uint64_t size,
                                                    unsigned supported) {
  (void)size;
  assert(!supported);
  return 0;
}
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
static void AdmissionRecordG1bAllocationInput(void *device,
                                               unsigned minimum,
                                               unsigned recommended) {
  (void)device; (void)minimum; (void)recommended;
}
#endif
static void *ExAllocatePool2(unsigned flags, size_t bytes, unsigned tag) {
  (void)flags; (void)tag;
  return malloc(bytes);
}
static void ExFreePoolWithTag(void *data, unsigned tag) {
  (void)tag; free(data);
}
static void RtlZeroMemory(void *data, size_t bytes) { memset(data, 0, bytes); }
static int AdmissionAllocationCreate(const ADMISSION_ALLOCATION_DESCRIPTION *desc,
                                     ALLOCATION_OBJECT *object) {
  object->Description = *desc;
  return 1;
}
static int AdmissionAllocationDestroy(ALLOCATION_OBJECT *object) {
  (void)object;
  return 1;
}
/* PITCH-1: render_allocation.c's display class (ScanoutCapable). */
static int AdmissionAllocationDisplayClass(unsigned type, unsigned bpp,
                                           unsigned cpu_visible) {
  return type == D3DKMDT_GDISURFACE_TEXTURE && bpp == 4u && cpu_visible == 0u;
}
"""


MAIN = r"""
int main(void) {
  ADMISSION_CONTEXT context = {1, NULL, 0, 0};
  INPUT native = {1, 1, 0x10000};
  DXGK_ALLOCATIONINFO info = {0};
  DXGKARG_CREATEALLOCATION args = {0};
  args.NumAllocations = 1;
  args.pAllocationInfo = &info;
  info.pPrivateDriverData = &native;
  info.PrivateDriverDataSize = sizeof(native);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
  assert(info.PreferredSegment.SegmentId0 == 2);
  assert(info.Size == 0x10000 && info.Alignment == 0x10000);
  assert(info.FlagsWddm2.CpuVisible == 1);
  /* EXP836: a local-only write set is refused by dxgkrnl; the admitted
   * shape for Mesa class BOs is the class0 shape. */
  assert(info.SupportedReadSegmentSet == ADMISSION_CPU_VISIBLE_SEGMENT_SET);
  assert(info.SupportedWriteSegmentSet == ADMISSION_CPU_VISIBLE_SEGMENT_SET);
  /* M2-c: AGX renders through GPU VA only; a class BO is not accessed
   * physically (contiguity / aperture mapping are not required). */
  assert(info.FlagsWddm2.AccessedPhysically == 0u);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  native.Size = 0x4000;
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &native;
  info.PrivateDriverDataSize = sizeof(native);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_INVALID_PARAMETER);
  assert(info.hAllocation == NULL);
  /* R145 decoder v2 supplies CpuVisible0. Check the real KMD output for
   * every native class: CPU staging is separate, local execution is mandatory. */
  for (unsigned cls = 1; cls <= 3; ++cls) {
    native.ClassId = cls;
    native.CpuVisible = 0;
    native.Size = (1u + 3u * cls) * 0x10000u;
    memset(&info, 0, sizeof(info));
    info.pPrivateDriverData = &native;
    info.PrivateDriverDataSize = sizeof(native);
    assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
    assert(info.FlagsWddm2.CpuVisible == 0);
    assert(info.FlagsWddm2.AccessedPhysically == 0);
    assert(info.SupportedWriteSegmentSet == ADMISSION_LOCAL_SEGMENT_SET);
    assert(info.PreferredSegment.SegmentId0 == ADMISSION_MEMORY_LOCAL_SEGMENT);
    assert(info.EvictionSegmentSet == 0);
    ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  }
  INPUT legacy = {0, 1, 0x10000};
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &legacy;
  info.PrivateDriverDataSize = sizeof(legacy);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
  /* EXP839: section-backed CPU-visible class0 surfaces stay in the aperture
   * and keep the physical-access shape. */
  assert(info.FlagsWddm2.AccessedPhysically == 1u);
  assert(info.SupportedReadSegmentSet == ADMISSION_APERTURE_SEGMENT_SET);
  assert(info.SupportedWriteSegmentSet == ADMISSION_APERTURE_SEGMENT_SET);
  assert(info.PreferredSegment.SegmentId0 == ADMISSION_MEMORY_APERTURE_SEGMENT);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  /* M2-f2: with the pool mapped, a CPU-visible class BO prefers segment 3
   * then the aperture and never lists the local segment (no 2<->3 move);
   * class0 surfaces keep their shapes. */
  replay_pool_present = 1;
  native.ClassId = 1; native.CpuVisible = 1; native.Size = 0x10000;
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &native;
  info.PrivateDriverDataSize = sizeof(native);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
  assert(info.PreferredSegment.SegmentId0 == ADMISSION_MEMORY_POOL_SEGMENT);
  assert(info.PreferredSegment.SegmentId1 == ADMISSION_MEMORY_APERTURE_SEGMENT);
  assert(info.SupportedReadSegmentSet ==
         (ADMISSION_POOL_SEGMENT_SET | ADMISSION_APERTURE_SEGMENT_SET));
  assert(info.SupportedWriteSegmentSet == info.SupportedReadSegmentSet);
  assert(!(info.SupportedReadSegmentSet & ADMISSION_LOCAL_SEGMENT_SET));
  assert(info.FlagsWddm2.CpuVisible == 1 && info.FlagsWddm2.AccessedPhysically == 0);
  /* M2-f5: its pages were reserved at creation ... */
  assert(replay_reserved == 0x10000u &&
         ((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->PoolReserved == 0x10000u);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  /* ... and a refused reservation is STATUS_NO_MEMORY from CreateAllocation,
   * never a later paging failure. */
  replay_reserve_fail = 1;
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &native;
  info.PrivateDriverDataSize = sizeof(native);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_NO_MEMORY);
  assert(replay_reserved == 0x10000u);
  replay_reserve_fail = 0;
  /* M2-f10 (EXP1270): a CPU-invisible class BO (the D3D UMD's canonical copy
   * of a resource above 16 MiB) lives in segment 3 only. Segment 2 is the
   * fixed firmware reserve (4 x 64 MiB targets exhausted it), and with no
   * aperture in its set VidMm evicts it to system memory instead of making
   * it resident in 4 KiB system pages the UAT cannot map. Its pages are
   * reserved at creation like every segment-3 BO. */
  native.CpuVisible = 0;
  native.Size = 0x20000;
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &native;
  info.PrivateDriverDataSize = sizeof(native);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
  assert(info.SupportedReadSegmentSet == ADMISSION_POOL_SEGMENT_SET);
  assert(info.SupportedWriteSegmentSet == ADMISSION_POOL_SEGMENT_SET);
  assert(info.PreferredSegment.SegmentId0 == ADMISSION_MEMORY_POOL_SEGMENT);
  assert(info.PreferredSegment.SegmentId1 == 0u);
  assert(info.EvictionSegmentSet == 0u);
  assert(info.FlagsWddm2.CpuVisible == 0 && info.FlagsWddm2.AccessedPhysically == 0);
  assert(replay_reserved == 0x30000u &&
         ((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->PoolReserved == 0x20000u);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  replay_reserve_fail = 1;
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &native;
  info.PrivateDriverDataSize = sizeof(native);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_NO_MEMORY);
  assert(info.hAllocation == NULL && replay_reserved == 0x30000u);
  replay_reserve_fail = 0;
  memset(&info, 0, sizeof(info));
  info.pPrivateDriverData = &legacy;
  info.PrivateDriverDataSize = sizeof(legacy);
  assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
  assert(info.SupportedWriteSegmentSet == ADMISSION_APERTURE_SEGMENT_SET);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  /* D1 (EXP3282): segment 2 is a fixed reserve shared by every process and
   * the scan-out pool. A D3D12 render target the runtime did not mark as a
   * primary asks for the pool; it is reserved there, never lists segment 2,
   * is addressed by GPU VA only and is never offered for scan-out. */
  {
    INPUT target = {0, 0, 0xfa0000};
    ADMISSION_PRESENT_RESOURCE_DATA resource = {0};
    const ULONGLONG before = replay_reserved;
    replay_resource_valid = 1;
    args.pPrivateDriverData = &resource;
    args.PrivateDriverDataSize = sizeof(resource);
    resource.Flags = ADMISSION_PRESENT_RESOURCE_POOL;
    memset(&info, 0, sizeof(info));
    info.pPrivateDriverData = &target;
    info.PrivateDriverDataSize = sizeof(target);
    assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
    assert(info.SupportedReadSegmentSet == ADMISSION_POOL_SEGMENT_SET);
    assert(info.SupportedWriteSegmentSet == ADMISSION_POOL_SEGMENT_SET);
    assert(info.PreferredSegment.SegmentId0 == ADMISSION_MEMORY_POOL_SEGMENT);
    assert(info.PreferredSegment.SegmentId1 == 0u);
    assert(info.FlagsWddm2.AccessedPhysically == 0u);
    assert(replay_reserved == before + 0xfa0000u);
    {
      const ADMISSION_ALLOCATION_HANDLE *made = info.hAllocation;
      assert(made->PoolReserved == 0xfa0000u && made->Presentation == 1 &&
             made->WrittenPrimary == 0 && made->ScanoutCapable == 0);
    }
    ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
    assert(replay_target_pool == 1 && replay_target_fallback == 0);
    /* No memory for the pool: the surface keeps the place and the shape it
     * had before, so nothing fails that ran; still no scan-out. */
    replay_reserve_fail = 1;
    memset(&info, 0, sizeof(info));
    info.pPrivateDriverData = &target;
    info.PrivateDriverDataSize = sizeof(target);
    assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
    assert(info.SupportedReadSegmentSet == ADMISSION_LOCAL_SEGMENT_SET);
    assert(info.SupportedWriteSegmentSet == ADMISSION_LOCAL_SEGMENT_SET);
    assert(info.PreferredSegment.SegmentId0 == ADMISSION_MEMORY_LOCAL_SEGMENT);
    assert(info.FlagsWddm2.AccessedPhysically == 1u);
    assert(((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->PoolReserved == 0u &&
           ((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->ScanoutCapable == 0);
    assert(replay_target_pool == 1 && replay_target_fallback == 1);
    ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
    replay_reserve_fail = 0;
    /* Back buffers (written primary or not) keep segment 2. */
    for (unsigned flags = 0; flags <= 1u; ++flags) {
      resource.Flags = flags;
      memset(&info, 0, sizeof(info));
      info.pPrivateDriverData = &target;
      info.PrivateDriverDataSize = sizeof(target);
      assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
      assert(info.SupportedWriteSegmentSet == ADMISSION_LOCAL_SEGMENT_SET);
      assert(info.FlagsWddm2.AccessedPhysically == 1u);
      assert(((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->ScanoutCapable == 1);
      ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
    }
    /* Without a pool the request falls back to segment 2, still no scan-out
     * (user mode answers "no direct flip" for the resource). */
    replay_pool_present = 0;
    resource.Flags = ADMISSION_PRESENT_RESOURCE_POOL;
    memset(&info, 0, sizeof(info));
    info.pPrivateDriverData = &target;
    info.PrivateDriverDataSize = sizeof(target);
    assert(AdmissionCreateAllocationImpl(&context, &args) == STATUS_SUCCESS);
    assert(info.SupportedWriteSegmentSet == ADMISSION_LOCAL_SEGMENT_SET);
    assert(((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->ScanoutCapable == 0);
    ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
    args.pPrivateDriverData = NULL;
    args.PrivateDriverDataSize = 0;
  }
  replay_pool_present = 0;
  return 0;
}
"""


class G4SegmentPlacementReplay(unittest.TestCase):
    def test_gpu_readable_g4_class_stays_in_local_segment(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "allocation.c"
            binary = Path(directory) / "allocation"
            source.write_text(SHIM + allocation_body() + MAIN)
            subprocess.run([os.environ.get("CC", "clang"), "-std=c11",
                            "-Wall", "-Wextra", "-Werror", str(source),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)

    def test_g1b_16kb_profile_keeps_the_exp836_admitted_shape(self):
        """EXP836: page-size hints were not what dxgkrnl required; the admitted
        Mesa class shape is identical in the 16-KiB G1b profile."""
        shim = SHIM.replace("#define ADMISSION_GPUVA_G1B_PAGE_PROFILE 0",
                            "#define ADMISSION_GPUVA_G1B_PAGE_PROFILE 16")
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "allocation.c"
            binary = Path(directory) / "allocation"
            source.write_text(shim + allocation_body() + MAIN)
            subprocess.run([os.environ.get("CC", "clang"), "-std=c11",
                            "-Wall", "-Wextra", "-Werror", str(source),
                            "-o", str(binary)], check=True)
            subprocess.run([str(binary)], check=True)
