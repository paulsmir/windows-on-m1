/* Machine contract decoder (ACPI buffer "ICFG", layout in apple_isp.h). */
#include "apple_isp.h"
#include "aisp_internal.h"

#include <string.h>

int aisp_machine_decode(const uint8_t *buf, size_t len, struct aisp_machine *out)
{
    if (!buf || !out || len < AISP_MACHINE_SIZE)
        return AISP_E_ARG;
    if (aisp_get64(buf) != AISP_MACHINE_MAGIC || aisp_get64(buf + 8) != AISP_MACHINE_VERSION)
        return AISP_E_FORMAT;
    for (size_t off = 0x10; off < AISP_MACHINE_SIZE; off += 8)
        if (aisp_get32(buf + off + 4) == AISP_SENTINEL_TAG)
            return AISP_E_STATE; /* Mu did not patch this field */
    memset(out, 0, sizeof(*out));
    uint64_t soc = aisp_get64(buf + 0x10), plat = aisp_get64(buf + 0x18), tf = aisp_get64(buf + 0x20);
    if (soc > 0xffffffffu || plat > 0xffffffffu || tf > 1)
        return AISP_E_FORMAT;
    out->soc_id = (uint32_t)soc;
    out->platform_id = (uint32_t)plat;
    out->temporal_filter = (uint32_t)tf;
    struct aisp_dma_view *v = &out->dma;
    v->low_ipa = aisp_get64(buf + 0x28);
    v->low_pa = aisp_get64(buf + 0x30);
    v->low_size = aisp_get64(buf + 0x38);
    v->ram_base = aisp_get64(buf + 0x40);
    v->ram_end = aisp_get64(buf + 0x48);
    if (v->ram_base >= v->ram_end || v->low_ipa + v->low_size < v->low_ipa ||
        v->low_pa + v->low_size < v->low_pa || ((v->low_ipa | v->low_pa | v->low_size) & 0xfffff))
        return AISP_E_FORMAT;
    for (unsigned i = 0; i < 2; i++) {
        struct aisp_segment *g = &out->seg[i];
        uint64_t size = aisp_get64(buf + 0x60 + 0x18 * i);
        g->phys = aisp_get64(buf + 0x50 + 0x18 * i);
        g->iova = aisp_get64(buf + 0x58 + 0x18 * i);
        if (size == 0 || size > 0x10000000u)
            return AISP_E_FORMAT;
        g->size = (uint32_t)size;
        uint64_t end = g->phys + g->size;
        if ((g->phys & (AISP_PAGE - 1)) || (g->iova & (AISP_PAGE - 1)) || end < g->phys ||
            (end > v->ram_base && g->phys < v->ram_end))
            return AISP_E_FORMAT; /* firmware must live outside Windows RAM */
    }
    const struct aisp_segment *t = &out->seg[0], *d = &out->seg[1];
    if (t->phys < d->phys + d->size && d->phys < t->phys + t->size)
        return AISP_E_FORMAT;
    if (t->iova + t->size > d->iova)
        return AISP_E_FORMAT;
    uint64_t fw = aisp_get64(buf + 0x80);
    if (fw <= AISP_OS_FW_UNKNOWN || fw >= AISP_OS_FW_COUNT)
        return AISP_E_REVISION;
    out->fw = (enum aisp_os_fw)fw;
    return AISP_OK;
}
