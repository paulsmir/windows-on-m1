/* h0bir.h - the one biometric record (BIR) that the sensor sends and the engine reads. */
#ifndef H0BIR_H
#define H0BIR_H

#include <windows.h>
#include <winbio_types.h>

#include "h0core.h"

/* Header, then our sample as the vendor data block; no standard (image) block, no signature. */
typedef struct H0_BIR {
    WINBIO_BIR Bir;
    WINBIO_BIR_HEADER Header;
    H0_SAMPLE Sample;
} H0_BIR;

static __inline void H0MakeBir(H0_BIR *bir, ULONG finger, ULONG serial)
{
    ZeroMemory(bir, sizeof(*bir));
    bir->Bir.HeaderBlock.Offset = FIELD_OFFSET(H0_BIR, Header);
    bir->Bir.HeaderBlock.Size = sizeof(bir->Header);
    bir->Bir.VendorDataBlock.Offset = FIELD_OFFSET(H0_BIR, Sample);
    bir->Bir.VendorDataBlock.Size = sizeof(bir->Sample);
    bir->Header.ValidFields = WINBIO_BIR_FIELD_CBEFF_HEADER_VERSION | WINBIO_BIR_FIELD_PATRON_HEADER_VERSION |
                              WINBIO_BIR_FIELD_BIOMETRIC_TYPE | WINBIO_BIR_FIELD_BIOMETRIC_SUBTYPE |
                              WINBIO_BIR_FIELD_BIOMETRIC_PURPOSE | WINBIO_BIR_FIELD_QUALITY;
    bir->Header.HeaderVersion = WINBIO_CBEFF_HEADER_VERSION;
    bir->Header.PatronHeaderVersion = WINBIO_PATRON_HEADER_VERSION;
    bir->Header.DataFlags = WINBIO_DATA_FLAG_RAW;
    bir->Header.Type = WINBIO_TYPE_FINGERPRINT;
    bir->Header.Subtype = WINBIO_SUBTYPE_NO_INFORMATION;
    bir->Header.Purpose = WINBIO_PURPOSE_VERIFY | WINBIO_PURPOSE_IDENTIFY | WINBIO_PURPOSE_ENROLL;
    bir->Header.DataQuality = WINBIO_DATA_QUALITY_NOT_SUPPORTED;
    bir->Header.BiometricDataFormat.Owner = WINBIO_NO_FORMAT_OWNER_AVAILABLE;
    bir->Header.BiometricDataFormat.Type = WINBIO_NO_FORMAT_TYPE_AVAILABLE;
    h0_sample_make(&bir->Sample, finger, serial);
}

#endif
