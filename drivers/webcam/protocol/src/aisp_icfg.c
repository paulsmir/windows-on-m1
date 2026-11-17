/* Boot-time completion of the machine contract (ACPI buffer ICFG) by the
 * platform firmware.  Pure functions: Mu's ACPI platform driver reads the ADT
 * and calls aisp_icfg_patch on the DSDT before it checksums and installs it;
 * the same code is host-tested here.  Reference algorithm in Python:
 * tools/generate_isp_contract.py patch_aml. */
#include "apple_isp.h"
#include "aisp_internal.h"

/* No libc here: this file also builds inside platform firmware. */
static int same8(const uint8_t *a, const uint8_t *b)
{
    for (unsigned i = 0; i < 8; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

int aisp_adt_segments(const uint8_t *prop, size_t len, struct aisp_segment seg[2])
{
    /* ADT "segment-ranges": entries of {u64 phys, u64 iova, u64 remap,
     * u32 size, u32 unk} (m1n1 struct adt_segment_ranges); text then data. */
    if (!prop || !seg || len < 2 * AISP_ADT_SEGMENT_SIZE || len % AISP_ADT_SEGMENT_SIZE)
        return AISP_E_FORMAT;
    for (unsigned i = 0; i < 2; i++) {
        const uint8_t *e = prop + i * AISP_ADT_SEGMENT_SIZE;
        seg[i].phys = aisp_get64(e);
        seg[i].iova = aisp_get64(e + 8);
        seg[i].remap = aisp_get64(e + 16);
        seg[i].size = aisp_get32(e + 24);
        if (seg[i].size == 0)
            return AISP_E_FORMAT;
    }
    return AISP_OK;
}

static size_t find_once(const uint8_t *hay, size_t len, const uint8_t needle[8], int *count)
{
    size_t at = (size_t)-1;
    *count = 0;
    for (size_t i = 0; len >= 8 && i <= len - 8; i++) {
        if (same8(hay + i, needle)) {
            if ((*count)++ == 0)
                at = i;
        }
    }
    return at;
}

int aisp_icfg_patch(uint8_t *aml, size_t len, const struct aisp_segment seg[2], enum aisp_os_fw fw)
{
    if (!aml || !seg || fw <= AISP_OS_FW_UNKNOWN || fw >= AISP_OS_FW_COUNT)
        return AISP_E_ARG;
    const uint64_t value[AISP_ICFG_BOOT_FIELDS] = {
        seg[0].phys, seg[0].iova, seg[0].size, seg[1].phys, seg[1].iova, seg[1].size, (uint64_t)fw,
    };
    size_t at[AISP_ICFG_BOOT_FIELDS];
    /* All or nothing: every sentinel must occur exactly once before any
     * byte changes, so a malformed table keeps its sentinels and the driver
     * fails closed. */
    for (unsigned i = 0; i < AISP_ICFG_BOOT_FIELDS; i++) {
        uint8_t needle[8];
        int count;
        aisp_put64(needle, ((uint64_t)AISP_SENTINEL_TAG << 32) | (i + 1));
        at[i] = find_once(aml, len, needle, &count);
        if (count != 1)
            return AISP_E_FORMAT;
    }
    for (unsigned i = 0; i < AISP_ICFG_BOOT_FIELDS; i++)
        aisp_put64(aml + at[i], value[i]);
    return AISP_OK;
}

/* IDAP (apple_isp.h "ISP DART address filter"): copy the ADT DART node's
 * "filter-data-instance-0" into the generated buffer.  Checks everything
 * before the first byte changes; writes the entries, then count last. */
int aisp_idap_patch(uint8_t *aml, size_t len, const uint8_t *prop, size_t prop_len)
{
    uint8_t magic[8];
    int count;
    if (!aml || !prop)
        return AISP_E_ARG;
    aisp_put64(magic, AISP_IDAP_MAGIC);
    size_t at = find_once(aml, len, magic, &count);
    if (count != 1 || len - at < AISP_IDAP_HEADER)
        return AISP_E_FORMAT;
    uint8_t *b = aml + at;
    uint32_t entry = aisp_get32(b + 0x10), cap = aisp_get32(b + 0x14);
    if (aisp_get32(b + 0x08) != AISP_IDAP_VERSION || aisp_get32(b + 0x0c) != AISP_DAPF_FORMAT_T8020 ||
        entry != AISP_DAPF_T8020_ENTRY || cap != AISP_IDAP_CAPACITY || len - at < AISP_IDAP_SIZE(entry))
        return AISP_E_FORMAT;
    if (aisp_get64(b + 0x18) != (((uint64_t)AISP_SENTINEL_TAG << 32) | AISP_IDAP_SENTINEL_ID))
        return AISP_E_FORMAT; /* already filled, or not a generated buffer */
    if (prop_len == 0 || prop_len % entry != 0 || prop_len / entry > cap)
        return AISP_E_FORMAT;
    for (size_t i = 0; i < (size_t)cap * entry; i++)
        b[AISP_IDAP_HEADER + i] = i < prop_len ? prop[i] : 0;
    aisp_put64(b + 0x18, (uint64_t)(prop_len / entry));
    return AISP_OK;
}
