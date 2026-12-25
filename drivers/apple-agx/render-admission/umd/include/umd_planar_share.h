#ifndef APPLE_AGX_UMD_PLANAR_SHARE_H
#define APPLE_AGX_UMD_PLANAR_SHARE_H
/* Shared NV12, P010 and P016 textures: how a planar format is written into
 * the allocation description two processes exchange.
 *
 * WINDOWS CONTRACT (Microsoft Learn, "Extended support for shared Texture2D
 * resources", DXGI_FORMAT): NV12, P010 and P016 textures with one level,
 * default usage and no CPU access can be shared by D3D11_RESOURCE_MISC_SHARED,
 * SHARED_KEYEDMUTEX and SHARED_KEYEDMUTEX | SHARED_NTHANDLE. The driver sees
 * one shared flag for all of them. The luma rows are followed by the chroma
 * rows at the same row pitch.
 *
 * TRANSLATION: one linear allocation, luma at 0, chroma at Pitch * Height.
 * The description keeps version 1: Format is the format's FOURCC (D3DDDIFORMAT
 * names no planar format, D3D9 uses these codes), BytesPerPixel the bytes of a
 * luma texel, Width and Height the luma size, and Size covers both planes. The
 * resource data's Format is the DXGI_FORMAT. An opener that knows only 32-bit
 * formats refuses it by both formats and by BytesPerPixel, and it is outside
 * the KMD's display class, so it is never scanned out.
 *
 * Both sides compute the description from format and size, and an opener
 * accepts no other one. Neutral types: tests/test_d3d11_planar_shared.py
 * compiles it on the host. */

#include "render_allocation.h"

/* The row alignment of the other shared surfaces; with an even height, chroma
 * starts on a 128-byte cache line. */
#define ADMISSION_UMD_PLANAR_PITCH_ALIGNMENT \
  ADMISSION_ALLOCATION_DISPLAY_PITCH_ALIGNMENT

/* The bytes of a luma texel, and the FOURCC; 0 for every other format. */
static inline unsigned int AdmissionUmdPlanarStorage(unsigned int DxgiFormat,
                                                     unsigned int *FourCc) {
  switch (DxgiFormat) {
  case 103u: /* DXGI_FORMAT_NV12 */
    *FourCc = 0x3231564eu;
    return 1u;
  case 104u: /* DXGI_FORMAT_P010 */
    *FourCc = 0x30313050u;
    return 2u;
  case 105u: /* DXGI_FORMAT_P016 */
    *FourCc = 0x36313050u;
    return 2u;
  default:
    *FourCc = 0u;
    return 0u;
  }
}

/* 0 for a format that is not planar and for a size 4:2:0 does not have. */
static inline int AdmissionUmdPlanarDescribe(
    unsigned int DxgiFormat, unsigned int Width, unsigned int Height,
    ADMISSION_ALLOCATION_DESCRIPTION *Description) {
  unsigned int fourCc;
  const unsigned int bytes = AdmissionUmdPlanarStorage(DxgiFormat, &fourCc);
  if (bytes == 0u || (Width & 1u) != 0u || (Height & 1u) != 0u ||
      Width > ADMISSION_PRESENTATION_MAX_EXTENT ||
      Height > ADMISSION_PRESENTATION_MAX_EXTENT ||
      !AdmissionAllocationDescribe(Width, Height, bytes,
                                   ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE,
                                   fourCc, 0u, Description))
    return 0;
  Description->Pitch =
      (Description->Pitch + ADMISSION_UMD_PLANAR_PITCH_ALIGNMENT - 1u) &
      ~(ADMISSION_UMD_PLANAR_PITCH_ALIGNMENT - 1u);
  Description->Size =
      ((unsigned long long)Description->Pitch * (Height + Height / 2u) + 127ULL) &
      ~127ULL;
  return 1;
}

/* The description of a shared resource of this DXGI_FORMAT, field by field. */
static inline int AdmissionUmdPlanarDescribed(
    unsigned int DxgiFormat, const ADMISSION_ALLOCATION_DESCRIPTION *Description) {
  ADMISSION_ALLOCATION_DESCRIPTION expected;
  return AdmissionAllocationDescriptionValid(Description) &&
         AdmissionUmdPlanarDescribe(DxgiFormat, Description->Width,
                                    Description->Height, &expected) &&
         Description->Type == expected.Type &&
         Description->Format == expected.Format &&
         Description->Pitch == expected.Pitch &&
         Description->BytesPerPixel == expected.BytesPerPixel &&
         Description->Size == expected.Size &&
         Description->CpuVisible == expected.CpuVisible;
}

#endif /* APPLE_AGX_UMD_PLANAR_SHARE_H */
