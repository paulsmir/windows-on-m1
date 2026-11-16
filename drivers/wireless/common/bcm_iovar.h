/* SPDX-License-Identifier: MIT */
/*
 * Broadcom firmware iovar buffers and the blob downloader framing, OS-independent and
 * host-tested.  Behaviour reference (ported, not copied): brcmfmac fwil.c
 * (brcmf_fil_iovar_data_set/get: "name\0" + payload, BRCMF_C_SET_VAR / GET_VAR) and
 * common.c (brcmf_c_download_blob / brcmf_c_download: 1400-byte chunks in
 * struct brcmf_dload_data_le), fwil_types.h, ISC licence, Broadcom + Asahi Linux.
 */
#ifndef BCM_IOVAR_H
#define BCM_IOVAR_H

#include "bcm_types.h"

#define BCM_C_UP                      2u
#define BCM_C_GET_REVINFO            98u
#define BCM_C_SET_SCAN_CHANNEL_TIME 185u
#define BCM_C_SET_SCAN_UNASSOC_TIME 187u
#define BCM_C_GET_VAR               262u
#define BCM_C_SET_VAR               263u
#define BCM_DEFAULT_SCAN_TIME        40u   /* BRCMF_DEFAULT_SCAN_CHANNEL/UNASSOC_TIME */

#define BCM_DLOAD_MAX_CHUNK   1400u        /* MAX_CHUNK_LEN */
#define BCM_DLOAD_HANDLER_VER 1u
#define BCM_DLOAD_VER_SHIFT   12u
#define BCM_DL_BEGIN          0x0002u
#define BCM_DL_END            0x0004u
#define BCM_DL_TYPE_CLM       2u           /* used for clmload, txcapload and calload */
#define BCM_DLOAD_HDR_LEN     12u

/* "name\0" + data[len] into out; returns the total length or 0 if it does not fit. */
size_t bcm_iovar_build(uint8_t *out, size_t cap, const char *name, const void *data, size_t len);
size_t bcm_iovar_build_u32(uint8_t *out, size_t cap, const char *name, uint32_t value);

/* Number of download chunks for a blob of total bytes (0 for an empty blob). */
uint32_t bcm_dload_chunks(size_t total);
/* Chunk at byte offset off: its flag (DL_BEGIN on the first, DL_END on the last, the
 * handler version always) and length.  -1 when off >= total. */
int bcm_dload_next(size_t total, size_t off, uint16_t *flag, uint32_t *len);
/* "var\0" + {le16 flag, le16 DL_TYPE_CLM, le32 len, le32 crc = 0} + data[len]. */
size_t bcm_dload_build(uint8_t *out, size_t cap, const char *var, uint16_t flag,
                       const uint8_t *data, uint32_t len);

/* struct brcmf_fil_country_le (12 bytes). */
typedef struct bcm_country {
    char abbrev[5];
    char ccode[5];
    int32_t rev;
} bcm_country;
int bcm_country_parse(const uint8_t *buf, size_t len, bcm_country *out);

#endif
