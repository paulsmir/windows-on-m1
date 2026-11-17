/* ISP DART address filter (DAPF): decode the IDAP contract buffer and plan
 * the register writes (docs/drivers/webcam/DAPF.md option A).  Write order
 * and slot layout follow m1n1 src/dapf.c dapf_init_t8020 (MIT), the code
 * m1n1 runs before every Linux boot. */
#include "apple_isp.h"
#include "aisp_internal.h"

#include <string.h>

int aisp_idap_decode(const uint8_t *buf, size_t len, struct aisp_dapf *out)
{
    if (!buf || !out || len < AISP_IDAP_HEADER)
        return AISP_E_ARG;
    if (aisp_get64(buf) != AISP_IDAP_MAGIC || aisp_get32(buf + 0x08) != AISP_IDAP_VERSION)
        return AISP_E_FORMAT;
    uint32_t format = aisp_get32(buf + 0x0c), entry = aisp_get32(buf + 0x10), cap = aisp_get32(buf + 0x14);
    if (format != AISP_DAPF_FORMAT_T8020 || entry != AISP_DAPF_T8020_ENTRY || cap != AISP_IDAP_CAPACITY ||
        len < AISP_IDAP_SIZE(entry))
        return AISP_E_FORMAT;
    uint64_t count = aisp_get64(buf + 0x18), base = aisp_get64(buf + 0x20);
    if ((count >> 32) == AISP_SENTINEL_TAG)
        return AISP_E_STATE; /* Mu did not fill it */
    if (count == 0 || count > cap || (base & 0x3fff) != 0 || base == 0)
        return AISP_E_FORMAT;
    memset(out, 0, sizeof(*out));
    out->format = format;
    out->count = (uint32_t)count;
    out->base = base;
    for (uint32_t i = 0; i < cap; i++) {
        const uint8_t *e = buf + AISP_IDAP_HEADER + (size_t)i * entry;
        if (i >= count) {
            for (uint32_t k = 0; k < entry; k++)
                if (e[k] != 0)
                    return AISP_E_FORMAT;
            continue;
        }
        /* {u64 start, u64 end, u8 unk1, u8 r0_hi, u8 r0_lo, u8 unk2, u32 r4} */
        struct aisp_dapf_entry *d = &out->entry[i];
        d->start = aisp_get64(e);
        d->end = aisp_get64(e + 8);
        uint8_t hi = e[17], lo = e[18];
        d->r4 = aisp_get32(e + 20);
        if (d->start > d->end || hi > 0xf || lo > 0xf)
            return AISP_E_FORMAT;
        d->r0 = (uint8_t)((hi << 4) | lo);
    }
    return AISP_OK;
}

int aisp_dapf_plan(const struct aisp_dapf *d, struct aisp_dapf_write *w, uint32_t cap, uint32_t *n)
{
    if (!d || !w || !n || d->format != AISP_DAPF_FORMAT_T8020 || d->count == 0 ||
        d->count > AISP_IDAP_CAPACITY)
        return AISP_E_ARG;
    if (cap < d->count * AISP_DAPF_WRITES_PER_ENTRY)
        return AISP_E_RANGE;
    uint32_t k = 0;
    for (uint32_t i = 0; i < d->count; i++) {
        const struct aisp_dapf_entry *e = &d->entry[i];
        uint64_t slot = d->base + (uint64_t)AISP_DAPF_SLOT * i;
        w[k++] = (struct aisp_dapf_write){slot + 0x04, e->r4, 32};
        w[k++] = (struct aisp_dapf_write){slot + 0x08, e->start, 64};
        w[k++] = (struct aisp_dapf_write){slot + 0x10, e->end, 64};
        w[k++] = (struct aisp_dapf_write){slot + 0x00, e->r0, 32}; /* enables the slot: last */
    }
    *n = k;
    return AISP_OK;
}

static bool overlaps(uint64_t start, uint64_t end_incl, uint64_t base, uint64_t size)
{
    return size != 0 && start < base + size && end_incl >= base;
}

int aisp_dapf_check_machine(const struct aisp_dapf *d, const struct aisp_machine *m)
{
    if (!d || !m || d->count == 0 || d->count > AISP_IDAP_CAPACITY)
        return AISP_E_ARG;
    const struct aisp_segment *t = &m->seg[0];
    if (t->size == 0 || d->entry[0].start != t->phys || d->entry[0].end != t->phys + t->size - 1)
        return AISP_E_STATE;
    const struct aisp_dma_view *v = &m->dma;
    for (uint32_t i = 0; i < d->count; i++) {
        const struct aisp_dapf_entry *e = &d->entry[i];
        if (overlaps(e->start, e->end, v->ram_base, v->ram_end - v->ram_base) ||
            overlaps(e->start, e->end, v->low_pa, v->low_size))
            return AISP_E_RANGE;
    }
    return AISP_OK;
}

bool aisp_dapf_slot_ok(const struct aisp_dapf_entry *e, uint32_t r0_word, uint32_t r4_word, uint64_t start,
                       uint64_t end)
{
    /* The END register stores bits 63:2 only: EXP2687 wrote 0x80152ffff and
     * read 0x80152fffc in every slot.  START, r0 and r4 read back exactly. */
    return e && (r0_word & 0xffu) == e->r0 && r4_word == e->r4 && start == e->start &&
           (end & ~(uint64_t)AISP_DAPF_END_IGNORED) == (e->end & ~(uint64_t)AISP_DAPF_END_IGNORED);
}
