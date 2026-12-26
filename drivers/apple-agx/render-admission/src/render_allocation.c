#include "render_allocation.h"

#define ADMISSION_ALLOCATION_NULL ((void *)0)
#define ADMISSION_ALLOCATION_U32_MAX 0xffffffffu
#define ADMISSION_ALLOCATION_U64_MAX (~0ULL)

int AdmissionPresentResourceDataValid(
    const ADMISSION_PRESENT_RESOURCE_DATA *Data) {
  return Data != ADMISSION_ALLOCATION_NULL &&
      Data->Magic == ADMISSION_PRESENT_RESOURCE_MAGIC &&
      (Data->Version == ADMISSION_PRESENT_RESOURCE_VERSION || Data->Version == 3u) &&
      Data->Bytes == sizeof(*Data) &&
      (Data->Flags & ~(ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY |
                       ADMISSION_PRESENT_RESOURCE_CONVERTED |
                       ADMISSION_PRESENT_RESOURCE_POOL |
                       ADMISSION_PRESENT_RESOURCE_GDI |
                       ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED)) == 0u &&
      ((Data->Flags & ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED) == 0u ||
       (Data->Flags & ADMISSION_PRESENT_RESOURCE_CONVERTED) != 0u) &&
      (Data->Version != 3u ||
       (Data->Flags & (ADMISSION_PRESENT_RESOURCE_CONVERTED |
                       ADMISSION_PRESENT_RESOURCE_POOL |
                       ADMISSION_PRESENT_RESOURCE_GDI)) == 0u) &&
      ((Data->Flags & ADMISSION_PRESENT_RESOURCE_GDI) == 0u ||
       (Data->Flags & (ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY |
                       ADMISSION_PRESENT_RESOURCE_CONVERTED)) == 0u) &&
      (Data->Flags & (ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY |
                      ADMISSION_PRESENT_RESOURCE_POOL)) !=
          (ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY |
           ADMISSION_PRESENT_RESOURCE_POOL) &&
      (Data->RefreshDenominator != 0u || Data->RefreshNumerator == 0u);
}

int AdmissionGdiSurfaceResource(ADMISSION_ALLOCATION_DESCRIPTION *Description,
                                ADMISSION_PRESENT_RESOURCE_DATA *Data) {
  unsigned int format;
  if (Data == ADMISSION_ALLOCATION_NULL ||
      !AdmissionAllocationDescriptionValid(Description) ||
      Description->Type > ADMISSION_ALLOCATION_TYPE_GDI_LOOKUPTABLE)
    return 0;
  switch (Description->Format) {
  case ADMISSION_ALLOCATION_FORMAT_A8R8G8B8:
    format = 87u; /* DXGI_FORMAT_B8G8R8A8_UNORM */
    break;
  case ADMISSION_ALLOCATION_FORMAT_X8R8G8B8:
    format = 88u; /* DXGI_FORMAT_B8G8R8X8_UNORM */
    break;
  case ADMISSION_ALLOCATION_FORMAT_A8B8G8R8:
  case ADMISSION_ALLOCATION_FORMAT_X8B8G8R8:
    format = 28u; /* DXGI_FORMAT_R8G8B8A8_UNORM; DXGI has no RGBX8 */
    break;
  case ADMISSION_ALLOCATION_FORMAT_A8:
    format = 65u; /* DXGI_FORMAT_A8_UNORM */
    break;
  default:
    return 0;
  }
  Description->Size = (Description->Size + 127ULL) & ~127ULL;
  Data->Magic = ADMISSION_PRESENT_RESOURCE_MAGIC;
  Data->Version = ADMISSION_PRESENT_RESOURCE_VERSION;
  Data->Bytes = (unsigned int)sizeof(*Data);
  Data->Flags = ADMISSION_PRESENT_RESOURCE_GDI |
      (Description->CpuVisible == 0u ? ADMISSION_PRESENT_RESOURCE_POOL : 0u);
  Data->Format = format;
  Data->RefreshNumerator = 0u;
  Data->RefreshDenominator = 0u;
  return 1;
}

void AdmissionPresentResourceRefreshRate(
    const ADMISSION_PRESENT_RESOURCE_DATA *Data, unsigned int *Numerator,
    unsigned int *Denominator) {
  if (Numerator == ADMISSION_ALLOCATION_NULL ||
      Denominator == ADMISSION_ALLOCATION_NULL)
    return;
  if (AdmissionPresentResourceDataValid(Data) &&
      Data->RefreshDenominator != 0u) {
    *Numerator = Data->RefreshNumerator;
    *Denominator = Data->RefreshDenominator;
    return;
  }
  *Numerator = 0u;
  *Denominator = 1u;
}

int AdmissionAllocationPresentStaging(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description) {
  return Description != ADMISSION_ALLOCATION_NULL &&
         Description->Type == ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING &&
         Description->Format == ADMISSION_ALLOCATION_FORMAT_X8R8G8B8 &&
         Description->BytesPerPixel == 4u && Description->CpuVisible == 1u;
}

int AdmissionAllocationDisplayClass(unsigned int Type,
                                    unsigned int BytesPerPixel,
                                    unsigned int CpuVisible) {
  return Type == ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE &&
         BytesPerPixel == 4u && CpuVisible == 0u;
}

unsigned int AdmissionAllocationPitchAlignment(unsigned int Type,
                                               unsigned int BytesPerPixel,
                                               unsigned int CpuVisible) {
  return AdmissionAllocationDisplayClass(Type, BytesPerPixel, CpuVisible)
             ? ADMISSION_ALLOCATION_DISPLAY_PITCH_ALIGNMENT
             : ADMISSION_ALLOCATION_PITCH_ALIGNMENT;
}

int AdmissionAllocationPitch(unsigned int Width, unsigned int BytesPerPixel,
                             unsigned int Type, unsigned int CpuVisible,
                             unsigned int *Pitch) {
  unsigned long long mask =
      (unsigned long long)AdmissionAllocationPitchAlignment(
          Type, BytesPerPixel, CpuVisible) - 1ULL;
  unsigned long long pitch;
  if (Pitch == ADMISSION_ALLOCATION_NULL || Width == 0u ||
      BytesPerPixel == 0u)
    return 0;
  /* At most 0xffffffff * 0xffffffff + mask: no 64-bit overflow. */
  pitch = ((unsigned long long)Width * BytesPerPixel + mask) & ~mask;
  if (pitch > ADMISSION_ALLOCATION_U32_MAX)
    return 0;
  *Pitch = (unsigned int)pitch;
  return 1;
}

unsigned long long AdmissionPresentationMaximumBytes(void) {
  unsigned int pitch = 0u;
  if (!AdmissionAllocationPitch(ADMISSION_PRESENTATION_MAX_EXTENT, 4u,
                                ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE, 0u,
                                &pitch))
    return 0ULL;
  return ((unsigned long long)pitch * ADMISSION_PRESENTATION_MAX_EXTENT +
          127ULL) & ~127ULL;
}

unsigned int AdmissionPresentationSizeCheck(
    unsigned int Width, unsigned int Height, unsigned long long Size,
    unsigned long long ClassMaximumBytes) {
  if (Width == 0u || Height == 0u ||
      Width > ADMISSION_PRESENTATION_MAX_EXTENT ||
      Height > ADMISSION_PRESENTATION_MAX_EXTENT)
    return ADMISSION_PRESENTATION_SIZE_EXTENT;
  if (Size == 0ULL || Size > AdmissionPresentationMaximumBytes() ||
      Size > ClassMaximumBytes)
    return ADMISSION_PRESENTATION_SIZE_BYTES;
  return ADMISSION_PRESENTATION_SIZE_OK;
}

int AdmissionAllocationDescribe(unsigned int Width, unsigned int Height,
                                unsigned int BytesPerPixel,
                                unsigned int Type, unsigned int Format,
                                unsigned int CpuVisible,
                                ADMISSION_ALLOCATION_DESCRIPTION *Description) {
  ADMISSION_ALLOCATION_DESCRIPTION candidate;
  unsigned int pitch = 0u;

  if (Description == ADMISSION_ALLOCATION_NULL || Width == 0u ||
      Height == 0u || BytesPerPixel == 0u || BytesPerPixel > 4u ||
      Type == 0u || Format == 0u || CpuVisible > 1u ||
      !AdmissionAllocationPitch(Width, BytesPerPixel, Type, CpuVisible,
                                &pitch))
    return 0;
  candidate.Magic = ADMISSION_ALLOCATION_MAGIC;
  candidate.Version = ADMISSION_ALLOCATION_VERSION;
  candidate.Type = Type;
  candidate.Format = Format;
  candidate.Width = Width;
  candidate.Height = Height;
  candidate.Pitch = pitch;
  candidate.BytesPerPixel = BytesPerPixel;
  candidate.Size = (unsigned long long)pitch * Height;
  candidate.CpuVisible = CpuVisible;
  candidate.Reserved = 0u;
  *Description = candidate;
  return 1;
}

int AdmissionAllocationDescriptionValid(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description) {
  ADMISSION_ALLOCATION_DESCRIPTION expected;
  if (Description == ADMISSION_ALLOCATION_NULL ||
      Description->Magic != ADMISSION_ALLOCATION_MAGIC ||
      Description->Version != ADMISSION_ALLOCATION_VERSION ||
      Description->Reserved != 0u ||
      !AdmissionAllocationDescribe(
          Description->Width, Description->Height,
          Description->BytesPerPixel, Description->Type,
          Description->Format, Description->CpuVisible, &expected))
    return 0;
  /* A larger pitch of the class alignment is admissible (a shared resource
   * may carry one); a display-class pitch off the 64-byte grid is not. */
  return Description->Pitch >= expected.Pitch &&
         Description->Pitch %
                 AdmissionAllocationPitchAlignment(
                     Description->Type, Description->BytesPerPixel,
                     Description->CpuVisible) == 0u &&
         Description->Size >= (unsigned long long)Description->Pitch * Description->Height;
}

int AdmissionAllocationContainsView(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description,
    unsigned int Width, unsigned int Height, unsigned int Pitch,
    unsigned long long ReferencedBytes) {
  unsigned long long rowBytes;
  unsigned long long viewBytes;
  if (!AdmissionAllocationDescriptionValid(Description) || Width == 0u ||
      Height == 0u || Width > Description->Width ||
      Height > Description->Height || Pitch != Description->Pitch ||
      ReferencedBytes == 0ULL || ReferencedBytes > Description->Size)
    return 0;
  rowBytes = (unsigned long long)Width * Description->BytesPerPixel;
  if (rowBytes > Pitch || (unsigned long long)Height >
                            ADMISSION_ALLOCATION_U64_MAX / Pitch)
    return 0;
  viewBytes = (unsigned long long)Pitch * Height;
  return viewBytes <= ReferencedBytes;
}

int AdmissionAllocationAlign64K(unsigned long long Size,
                                unsigned long long *AlignedSize) {
  unsigned long long mask = ADMISSION_ALLOCATION_ALIGNMENT - 1ULL;
  if (AlignedSize == ADMISSION_ALLOCATION_NULL || Size == 0ULL ||
      Size > ADMISSION_ALLOCATION_U64_MAX - mask)
    return 0;
  *AlignedSize = (Size + mask) & ~mask;
  return *AlignedSize != 0ULL;
}

unsigned long long AdmissionAllocationPitchAlignedSize(
    unsigned long long Size, unsigned int PitchAlignedSegmentSupported) {
  unsigned long long aligned = 0ULL;
  return PitchAlignedSegmentSupported != 0u &&
                 AdmissionAllocationAlign64K(Size, &aligned)
             ? aligned
             : 0ULL;
}

int AdmissionAllocationCreate(
    const ADMISSION_ALLOCATION_DESCRIPTION *Description,
    ADMISSION_ALLOCATION_OBJECT *Allocation) {
  ADMISSION_ALLOCATION_OBJECT candidate;
  if (!AdmissionAllocationDescriptionValid(Description) ||
      Allocation == ADMISSION_ALLOCATION_NULL)
    return 0;
  candidate.Magic = ADMISSION_ALLOCATION_OBJECT_MAGIC;
  candidate.OpenCount = 0u;
  candidate.Description = *Description;
  *Allocation = candidate;
  return 1;
}

int AdmissionAllocationOpen(ADMISSION_ALLOCATION_OBJECT *Allocation) {
  if (Allocation == ADMISSION_ALLOCATION_NULL ||
      Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC ||
      Allocation->OpenCount == ADMISSION_ALLOCATION_U32_MAX)
    return 0;
  ++Allocation->OpenCount;
  return 1;
}

int AdmissionAllocationClose(ADMISSION_ALLOCATION_OBJECT *Allocation) {
  if (Allocation == ADMISSION_ALLOCATION_NULL ||
      Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC ||
      Allocation->OpenCount == 0u)
    return 0;
  --Allocation->OpenCount;
  return 1;
}

int AdmissionAllocationDestroy(ADMISSION_ALLOCATION_OBJECT *Allocation) {
  if (Allocation == ADMISSION_ALLOCATION_NULL ||
      Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC ||
      Allocation->OpenCount != 0u)
    return 0;
  Allocation->Magic = 0u;
  return 1;
}
