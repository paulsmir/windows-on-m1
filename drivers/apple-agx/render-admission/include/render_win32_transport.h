#ifndef APPLE_AGX_RENDER_WIN32_TRANSPORT_H
#define APPLE_AGX_RENDER_WIN32_TRANSPORT_H

#include "apple_agx_win32_abi.h"
#include "apple_agx_win32_device_info.h"
#include "render_allocation.h"

#define ADMISSION_WIN32_CONTEXT_MAGIC 0x43574157u /* "WAWC" */
#define ADMISSION_WIN32_CONTEXT_VERSION 1u
#define ADMISSION_WIN32_ALLOCATION_MAGIC 0x41415741u /* "AWAA" */
#define ADMISSION_WIN32_ALLOCATION_VERSION 1u
#define ADMISSION_WIN32_ALLOCATION_VERSION_LOCAL 2u
#define ADMISSION_WIN32_ALLOCATION_VERSION_NATIVE 3u
#define ADMISSION_NATIVE_STAGING_MAGIC 0x534e4741u /* "AGNS" */
#define ADMISSION_NATIVE_STAGING_MAX_BYTES (128u * 1024u * 1024u)
/* RC62 (EXP1984): native staging BOs are aperture-only ExistingSysMem, so all
 * of them together must fit in segment 1 (256 MiB CommitLimit, the NON_LOCAL
 * budget group) beside every other aperture placement. The aggregate native
 * capacity is at most this and at most a quarter of the aperture limit. */
#define ADMISSION_NATIVE_STAGING_BUDGET_BYTES (64u * 1024u * 1024u)
#define ADMISSION_NATIVE_STAGING_APERTURE_SHARE 4u
/* Private native storage intent, not a D3DKMDT_GDISURFACETYPE declaration. */
#define ADMISSION_WIN32_ALLOCATION_GPU_LOCAL 0x100u
#define ADMISSION_WIN32_ALLOCATION_STAGING_CPUVISIBLE 2u
#define ADMISSION_WIN32_ALLOCATION_FORMAT_A8 28u

/* R1 (EXP2719) revision of the class-buffer private data. Version above is
 * not a layout revision: it names the storage kind (1 CPU-visible, 2
 * GPU-local, 3 native staging) and the KMD matches it exactly, so it cannot
 * be bumped for a new field. The revision is the first reserved word
 * instead: Reserved[0] carries ADMISSION_WIN32_ALLOCATION_INTENT_* bits, and
 * the KMD announces that it accepts them with
 * AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE.
 *   old UMD, new KMD: the word is 0 -> parsed as before, no mark.
 *   new UMD, old KMD: the feature is absent -> the UMD sends 0
 *     (AdmissionWin32AllocationIntent), the request is byte-for-byte the old
 *     one. (An old KMD refuses any nonzero word.)
 * Reserved[1] stays 0, and the native staging form (Version 3, which takes
 * no pool reservation) keeps both words 0. (The qualification-only R105 request keeps its own
 * meaning of both words, selected by ADMISSION_R105_MAGIC in Reserved[0].)
 * MUST_COMPLETE: the D3D12 UMD issued this creation inside an
 * ExecuteCommandLists replay; the pool may cover it from its emergency
 * reserve when the memory floor refuses it (render_pool_slab.h). */
#define ADMISSION_WIN32_ALLOCATION_INTENT_MUST_COMPLETE 0x1u
#define ADMISSION_WIN32_ALLOCATION_INTENT_KNOWN \
  ADMISSION_WIN32_ALLOCATION_INTENT_MUST_COMPLETE

/* Fixed-width fields only: identical for ARM64, x64 and WOW64 x86 UMDs. */
typedef struct _ADMISSION_WIN32_ALLOCATION_CREATE {
  APPLE_AGX_U32 Magic;
  APPLE_AGX_U16 Version;
  APPLE_AGX_U16 Bytes;
  APPLE_AGX_U32 ClassId;
  APPLE_AGX_U32 Flags;
  APPLE_AGX_U32 Reserved[2]; /* [0]: ADMISSION_WIN32_ALLOCATION_INTENT_* */
  ADMISSION_ALLOCATION_DESCRIPTION Allocation;
} ADMISSION_WIN32_ALLOCATION_CREATE;

/* UMD side: the intent word of a creation. InReplay: issued by the thread
 * that is inside the D3D12 owner's ExecuteCommandLists replay. */
static __inline APPLE_AGX_U32 AdmissionWin32AllocationIntent(
    APPLE_AGX_U32 DeviceFeatures, int InReplay) {
  return InReplay &&
         (DeviceFeatures & AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE) != 0u
      ? ADMISSION_WIN32_ALLOCATION_INTENT_MUST_COMPLETE : 0u;
}

/* Fixed-width buffered wire ABI, identical for ARM64/x64/WOW64. */
typedef struct _ADMISSION_NATIVE_STAGING_REQUEST {
  APPLE_AGX_U32 Magic, Version, Bytes, Capacity;
  APPLE_AGX_U64 Token, UserVa; /* zero on input; user VA only on output */
} ADMISSION_NATIVE_STAGING_REQUEST;

typedef struct _ADMISSION_NATIVE_STAGING_ALLOCATION {
  ADMISSION_WIN32_ALLOCATION_CREATE Create;
  APPLE_AGX_U64 Token, Offset;
} ADMISSION_NATIVE_STAGING_ALLOCATION;

typedef struct _ADMISSION_WIN32_CONTEXT_CREATE {
  APPLE_AGX_U32 Magic;
  APPLE_AGX_U16 Version;
  APPLE_AGX_U16 Bytes;
  APPLE_AGX_U32 Generation;
  APPLE_AGX_U32 Reserved;
} ADMISSION_WIN32_CONTEXT_CREATE;

typedef struct _ADMISSION_WIN32_ALLOCATION_FACT {
  APPLE_AGX_U64 AllocationToken;
  APPLE_AGX_U64 Bytes;
  APPLE_AGX_U32 SegmentId;
  APPLE_AGX_U32 Writable;
  APPLE_AGX_U32 ActiveForDisplay;
  APPLE_AGX_U32 Generation;
  APPLE_AGX_U32 ClassId;
  APPLE_AGX_U32 Flags;
} ADMISSION_WIN32_ALLOCATION_FACT;

typedef struct _ADMISSION_WIN32_RENDER_SNAPSHOT {
  APPLE_AGX_U32 Bytes;
  APPLE_AGX_U32 Generation;
  unsigned char Storage[APPLE_AGX_WIN32_COMMAND_MAX_BYTES];
  APPLE_AGX_WIN32_COMMAND_VIEW View;
  ADMISSION_WIN32_ALLOCATION_FACT
      Facts[APPLE_AGX_WIN32_COMMAND_MAX_REFERENCES];
} ADMISSION_WIN32_RENDER_SNAPSHOT;

typedef int (*ADMISSION_WIN32_LOOKUP_ALLOCATION)(
    void *Context, APPLE_AGX_U32 AllocationIndex,
    ADMISSION_WIN32_ALLOCATION_FACT *Fact);

typedef enum _ADMISSION_WIN32_TRANSPORT_RESULT {
  AdmissionWin32TransportSuccess = 0,
  AdmissionWin32TransportArgument,
  AdmissionWin32TransportStaleGeneration,
  AdmissionWin32TransportLookup,
  AdmissionWin32TransportAlignment,
  AdmissionWin32TransportRange,
  AdmissionWin32TransportAccess,
  AdmissionWin32TransportActiveDisplay,
  AdmissionWin32TransportOverlap,
  AdmissionWin32TransportContext,
  AdmissionWin32TransportClass,
} ADMISSION_WIN32_TRANSPORT_RESULT;

/* The size bound of the retained-root arenas every class BO once lived in. */
#define ADMISSION_WIN32_ALLOCATION_LEGACY_MAX_BYTES 0x01000000ULL

ADMISSION_WIN32_TRANSPORT_RESULT AdmissionWin32AllocationCreateValidate(
    const void *PrivateData, APPLE_AGX_U32 PrivateDataBytes,
    ADMISSION_ALLOCATION_DESCRIPTION *Description,
    APPLE_AGX_U32 *ClassId, APPLE_AGX_U32 *Flags);
/* M2-f7: as above, but a General-class BO may be as large as
 * MaximumGeneralBytes (the segment it is placed in) when that exceeds the
 * legacy bound. Shader and encoder BOs keep the legacy bound. */
/* R1: the known ADMISSION_WIN32_ALLOCATION_INTENT_* bits of class-buffer
 * private data that AdmissionWin32AllocationCreateValidate[Ex] accepted; 0
 * for the bare description form, the native staging form (which must carry
 * none), a wrong size or a wrong magic. */
APPLE_AGX_U32 AdmissionWin32AllocationCreateIntent(
    const void *PrivateData, APPLE_AGX_U32 PrivateDataBytes);
ADMISSION_WIN32_TRANSPORT_RESULT AdmissionWin32AllocationCreateValidateEx(
    const void *PrivateData, APPLE_AGX_U32 PrivateDataBytes,
    ADMISSION_ALLOCATION_DESCRIPTION *Description,
    APPLE_AGX_U32 *ClassId, APPLE_AGX_U32 *Flags,
    APPLE_AGX_U64 MaximumGeneralBytes);

APPLE_AGX_BOOL AdmissionWin32AllocationUsesGpuVa(APPLE_AGX_U32 ClassId);

ADMISSION_WIN32_TRANSPORT_RESULT AdmissionWin32ContextCreateValidate(
    const void *PrivateData, APPLE_AGX_U32 PrivateDataBytes,
    APPLE_AGX_BOOL SystemOrGdi, APPLE_AGX_BOOL LegacyQualificationAllowed,
    APPLE_AGX_U32 *Generation, APPLE_AGX_BOOL *Win32Transport);

ADMISSION_WIN32_TRANSPORT_RESULT AdmissionWin32ValidateReferences(
    const APPLE_AGX_WIN32_COMMAND_VIEW *View,
    APPLE_AGX_U32 ExpectedGeneration,
    ADMISSION_WIN32_LOOKUP_ALLOCATION Lookup, void *LookupContext,
    ADMISSION_WIN32_ALLOCATION_FACT *Facts,
    APPLE_AGX_U32 FactCapacity);

#endif /* APPLE_AGX_RENDER_WIN32_TRANSPORT_H */
