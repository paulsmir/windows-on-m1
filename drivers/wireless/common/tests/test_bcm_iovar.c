/* SPDX-License-Identifier: MIT */
/* Host test of bcm_iovar.c: iovar buffers and the brcmfmac blob downloader framing. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "../bcm_iovar.h"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((unsigned)p[0] | (unsigned)p[1] << 8); }

int main(void)
{
    uint8_t b[2048];
    static const uint8_t mac[6] = {2, 0, 0x5e, 1, 2, 3};
    size_t n;

    /* brcmf_fil_iovar_data_set: "name\0" + payload */
    n = bcm_iovar_build(b, sizeof(b), "cur_etheraddr", mac, 6);
    assert(n == 14 + 6 && memcmp(b, "cur_etheraddr\0", 14) == 0 && memcmp(b + 14, mac, 6) == 0);
    n = bcm_iovar_build(b, sizeof(b), "ver", NULL, 0);
    assert(n == 4 && b[3] == 0);
    assert(bcm_iovar_build(b, 5, "cur_etheraddr", mac, 6) == 0);
    /* int set: 4-byte little endian */
    n = bcm_iovar_build_u32(b, sizeof(b), "mpc", 1);
    assert(n == 8 && rd32(b + 4) == 1);

    /* brcmf_c_download_blob: 1400-byte chunks, DL_BEGIN first, DL_END last,
     * flag |= DLOAD_HANDLER_VER << 12, dload_type DL_TYPE_CLM, crc 0 */
    assert(bcm_dload_chunks(35621) == 26);
    assert(bcm_dload_chunks(2112) == 2 && bcm_dload_chunks(697) == 1);
    assert(bcm_dload_chunks(2800) == 2 && bcm_dload_chunks(0) == 0);
    {
        uint8_t blob[3000];
        uint32_t off = 0, len = 0, i;
        uint16_t flag = 0;
        for (i = 0; i < sizeof(blob); i++)
            blob[i] = (uint8_t)i;
        /* chunk 0 of 2800 */
        assert(bcm_dload_next(2800, 0, &flag, &len) == 0 && len == 1400 && flag == (0x2u | 0x1000u));
        n = bcm_dload_build(b, sizeof(b), "clmload", flag, blob, len);
        assert(n == 8 + 12 + 1400 && memcmp(b, "clmload\0", 8) == 0);
        assert(rd16(b + 8) == 0x1002 && rd16(b + 10) == 2 && rd32(b + 12) == 1400 && rd32(b + 16) == 0);
        assert(b[20] == 0 && b[21] == 1);
        off = 1400;
        assert(bcm_dload_next(2800, off, &flag, &len) == 0 && len == 1400 && flag == (0x4u | 0x1000u));
        /* single chunk: BEGIN | END */
        assert(bcm_dload_next(697, 0, &flag, &len) == 0 && len == 697 && flag == (0x6u | 0x1000u));
        /* last partial chunk */
        assert(bcm_dload_next(35621, 25u * 1400u, &flag, &len) == 0 && len == 621 && flag == (0x4u | 0x1000u));
        assert(bcm_dload_next(35621, 1400, &flag, &len) == 0 && len == 1400 && flag == 0x1000u);
        assert(bcm_dload_next(35621, 35621, &flag, &len) != 0);
        /* the largest chunk iovar fits the probe's 1518-byte ioctl request buffer */
        assert(bcm_dload_build(b, 1518, "txcapload", 0x1000, blob, 1400) == 10 + 12 + 1400);
        assert(bcm_dload_build(b, 1400, "clmload", 0x1000, blob, 1400) == 0);
    }

    /* struct brcmf_fil_country_le {char abbrev[4]; le32 rev; char ccode[4]} */
    {
        static const uint8_t c[12] = {'X', 'Z', 0, 0, 0, 0, 0, 0, 'X', 'Z', 0, 0};
        bcm_country cty;
        assert(bcm_country_parse(c, sizeof(c), &cty) == 0);
        assert(strcmp(cty.abbrev, "XZ") == 0 && strcmp(cty.ccode, "XZ") == 0 && cty.rev == 0);
        assert(bcm_country_parse(c, 11, &cty) != 0);
    }
    printf("test_bcm_iovar: all tests passed\n");
    return 0;
}
