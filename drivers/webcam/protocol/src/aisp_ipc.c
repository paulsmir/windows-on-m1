/* Apple ISP IPC: messages, channel table, boot args, IOVA plan, buffers.
 * Layouts follow m1n1 proxyclient/m1n1/fw/isp (see apple_isp.h). */
#include "apple_isp.h"
#include "aisp_internal.h"

#include <string.h>

void aisp_put32(uint8_t *p, uint32_t v)
{
    for (unsigned i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

void aisp_put64(uint8_t *p, uint64_t v)
{
    for (unsigned i = 0; i < 8; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

uint32_t aisp_get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

uint64_t aisp_get64(const uint8_t *p)
{
    return (uint64_t)aisp_get32(p) | ((uint64_t)aisp_get32(p + 4) << 32);
}

void aisp_msg_pack(const struct aisp_msg *msg, uint8_t out[AISP_MSG_SIZE])
{
    for (unsigned i = 0; i < 8; i++)
        aisp_put64(out + 8 * i, msg->arg[i]);
}

void aisp_msg_unpack(const uint8_t in[AISP_MSG_SIZE], struct aisp_msg *msg)
{
    for (unsigned i = 0; i < 8; i++)
        msg->arg[i] = aisp_get64(in + 8 * i);
}

/* ----------------------------------------------------------- channels --- */
static const char *const chan_names[AISP_CHAN_MAX] = {
    "TERMINAL", "IO", "DEBUG", "BUF_H2T", "BUF_T2H", "SHAREDMALLOC", "IO_T2H",
};

int aisp_chan_table_parse(const uint8_t *buf, size_t len, uint32_t count,
                          struct aisp_chan_table *out)
{
    if (!buf || !out || count != AISP_IPC_CHANNEL_COUNT ||
        len < (size_t)count * AISP_CHAN_DESC_SIZE)
        return AISP_E_ARG;
    memset(out, 0, sizeof(*out));
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *d = buf + (size_t)i * AISP_CHAN_DESC_SIZE;
        char name[AISP_CHAN_NAME_MAX + 1];
        memcpy(name, d, AISP_CHAN_NAME_MAX);
        name[AISP_CHAN_NAME_MAX] = 0;
        int id = -1;
        for (int k = 0; k < AISP_CHAN_MAX; k++)
            if (!strcmp(name, chan_names[k]))
                id = k;
        if (id < 0 || out->ring[id].present)
            return AISP_E_FORMAT;
        struct aisp_ring *r = &out->ring[id];
        r->type = aisp_get32(d + 0x40);
        r->src = aisp_get32(d + 0x44);
        r->num = aisp_get32(d + 0x48);
        r->iova = aisp_get32(d + 0x50);
        r->cursor = 0;
        if (r->num == 0 || r->num > 4096 || r->src > 31 || r->type > AISP_CHAN_TYPE_TERMINAL ||
            (uint64_t)r->iova + (uint64_t)r->num * AISP_MSG_SIZE > 0x100000000ull)
            return AISP_E_FORMAT;
        r->present = true;
    }
    return AISP_OK;
}

uint32_t aisp_ring_doorbell(const struct aisp_ring *ring) { return 1u << ring->src; }

uint32_t aisp_ring_slot_iova(const struct aisp_ring *ring, uint32_t index)
{
    return ring->iova + (index % ring->num) * AISP_MSG_SIZE;
}

void aisp_ring_advance(struct aisp_ring *ring)
{
    ring->cursor = (ring->cursor + 1 >= ring->num) ? 0 : ring->cursor + 1;
}

bool aisp_h2t_acked(uint64_t request_arg0, const struct aisp_msg *slot)
{
    return slot->arg[0] == (request_arg0 | AISP_MSG_ACK);
}

bool aisp_t2h_pending(const struct aisp_msg *slot)
{
    uint64_t low = slot->arg[0] & 0xf;
    return low != AISP_MSG_ACK && low != AISP_MSG_TERMINAL_ACK;
}

void aisp_tm_reply(struct aisp_msg *rsp)
{
    memset(rsp, 0, sizeof(*rsp));
    rsp->arg[0] = AISP_MSG_ACK;
}

/* ---------------------------------------------------------- boot args --- */
void aisp_bootargs_pack(const struct aisp_bootargs *ba, uint8_t out[AISP_BOOTARGS_SIZE])
{
    memset(out, 0, AISP_BOOTARGS_SIZE);
    aisp_put64(out + 0x08, ba->ipc_iova);
    aisp_put64(out + 0x10, ba->shared_base);
    aisp_put64(out + 0x18, ba->shared_size);
    aisp_put64(out + 0x20, ba->extra_iova);
    aisp_put64(out + 0x28, ba->extra_size);
    aisp_put32(out + 0x30, ba->platform_id);
    /* 0x38..0x4f: log buffer address/size/entry size, left 0 like Asahi. */
    aisp_put32(out + 0x50, ba->ipc_size);
    aisp_put32(out + 0x68, ba->unk5);
    aisp_put32(out + 0xa4, ba->unk7);
    aisp_put32(out + 0xbc, ba->unk_iova1);
    aisp_put32(out + 0x17c, ba->unk9);
}

/* ------------------------------------------------------------ IOVA plan -- */
int aisp_heap_top_for(uint32_t revision, enum aisp_os_fw fw, uint64_t *heap_top)
{
    if (!heap_top || revision != AISP_REVISION_T8103)
        return AISP_E_REVISION;
    switch (fw) {
    case AISP_OS_FW_12_3:
    case AISP_OS_FW_12_4:
        *heap_top = 0x1800000;
        return AISP_OK;
    case AISP_OS_FW_13_5:
        *heap_top = 0x1000000;
        return AISP_OK;
    default:
        return AISP_E_REVISION;
    }
}

int aisp_boot_values_parse(const uint64_t v[AISP_BOOT_VALUE_COUNT], struct aisp_segment seg[2],
                           enum aisp_os_fw *fw)
{
    if (!v || !seg || !fw)
        return AISP_E_ARG;
    for (unsigned i = 0; i < AISP_BOOT_VALUE_COUNT; i++)
        if ((v[i] >> 32) == 0x49504154u) /* "IPAT": Mu did not patch */
            return AISP_E_STATE;
    memset(seg, 0, 2 * sizeof(seg[0]));
    for (unsigned i = 0; i < 2; i++) {
        seg[i].phys = v[3 * i + 0];
        seg[i].iova = v[3 * i + 1];
        if (v[3 * i + 2] == 0 || v[3 * i + 2] > 0x10000000u)
            return AISP_E_FORMAT;
        seg[i].size = (uint32_t)v[3 * i + 2];
        uint64_t end = seg[i].phys + seg[i].size;
        if ((seg[i].phys & (AISP_PAGE - 1)) || (seg[i].iova & (AISP_PAGE - 1)) ||
            end < seg[i].phys || (end > AISP_GUEST_RAM_BASE && seg[i].phys < AISP_GUEST_RAM_END))
            return AISP_E_FORMAT; /* firmware must live outside Windows RAM */
    }
    if (seg[0].phys < seg[1].phys + seg[1].size && seg[1].phys < seg[0].phys + seg[0].size)
        return AISP_E_FORMAT;
    if (seg[0].iova + seg[0].size > seg[1].iova)
        return AISP_E_FORMAT;
    if (v[6] != AISP_OS_FW_12_3 && v[6] != AISP_OS_FW_12_4 && v[6] != AISP_OS_FW_13_5)
        return AISP_E_REVISION;
    *fw = (enum aisp_os_fw)v[6];
    return AISP_OK;
}

static bool aligned(uint64_t v) { return (v & (AISP_PAGE - 1)) == 0; }

int aisp_plan_static(const struct aisp_segment seg[2], uint64_t heap_top,
                     struct aisp_iova_plan *plan)
{
    if (!seg || !plan)
        return AISP_E_ARG;
    memset(plan, 0, sizeof(*plan));
    plan->text_iova = seg[0].iova;
    plan->text_size = seg[0].size;
    plan->data_iova = seg[1].iova;
    plan->data_size = seg[1].size;
    if (seg[0].size == 0 || seg[1].size == 0 || !aligned(seg[0].iova) ||
        !aligned(seg[1].iova) || !aligned(seg[0].phys) || !aligned(seg[1].phys) ||
        seg[0].iova + seg[0].size > seg[1].iova)
        return AISP_E_FORMAT;
    plan->heap_iova = seg[1].iova + ((seg[1].size + AISP_PAGE - 1) & ~(uint64_t)(AISP_PAGE - 1));
    if (!aligned(heap_top) || heap_top <= plan->heap_iova)
        return AISP_E_RANGE;
    plan->heap_top = heap_top;
    plan->heap_size = heap_top - plan->heap_iova;
    plan->ipc_iova = heap_top + AISP_GUARD;
    plan->ipc_size = AISP_IPC_SIZE;
    return AISP_OK;
}

int aisp_plan_after_stage1(const struct aisp_stage1_report *rep, struct aisp_iova_plan *plan)
{
    if (!rep || !plan || plan->ipc_iova == 0)
        return AISP_E_ARG;
    if (rep->chan_count != AISP_IPC_CHANNEL_COUNT)
        return AISP_E_FORMAT;
    /* Boot args and the command scratch must fit inside the IPC region. */
    if ((uint64_t)rep->args_offset + 0x40 + AISP_BOOTARGS_SIZE + 0x40 + AISP_CMD_SCRATCH >
        AISP_IPC_SIZE)
        return AISP_E_RANGE;
    if (rep->extra_size == 0 || !aligned(rep->extra_size) || rep->extra_size > 0x10000000u)
        return AISP_E_RANGE;
    plan->extra_iova = plan->ipc_iova + plan->ipc_size + AISP_GUARD;
    plan->extra_size = rep->extra_size;
    plan->bootargs_iova = plan->ipc_iova + rep->args_offset + 0x40;
    plan->cmd_iova = plan->bootargs_iova + AISP_BOOTARGS_SIZE + 0x40;
    plan->dyn_base = plan->extra_iova + plan->extra_size + AISP_GUARD;
    plan->dyn_limit = AISP_DART_VM_SIZE;
    if (plan->dyn_base >= plan->dyn_limit)
        return AISP_E_RANGE;
    return AISP_OK;
}

void aisp_bootargs_from_plan(const struct aisp_iova_plan *plan, uint32_t platform_id,
                             struct aisp_bootargs *ba)
{
    memset(ba, 0, sizeof(*ba));
    ba->ipc_iova = plan->ipc_iova;
    ba->shared_base = plan->heap_top & 0xffffffffull;
    ba->shared_size = AISP_SHARED_LIMIT - ba->shared_base;
    ba->extra_iova = plan->extra_iova;
    ba->extra_size = plan->extra_size;
    ba->platform_id = platform_id;
    ba->ipc_size = (uint32_t)plan->ipc_size;
    ba->unk5 = 0x40;
    ba->unk7 = 0x1;
    ba->unk_iova1 = (uint32_t)(plan->bootargs_iova + AISP_BOOTARGS_SIZE - 0xc);
    ba->unk9 = 0x3;
}

/* --------------------------------------------------------- allocator --- */
void aisp_iova_init(struct aisp_iova_alloc *a, uint64_t base, uint64_t limit)
{
    memset(a, 0, sizeof(*a));
    a->base = base;
    a->limit = limit;
}

int aisp_iova_alloc(struct aisp_iova_alloc *a, uint64_t size, uint32_t tag, uint64_t *iova)
{
    if (!a || !iova || size == 0 || size > a->limit)
        return AISP_E_ARG;
    if (a->count >= AISP_IOVA_SLOTS)
        return AISP_E_NOMEM;
    size = (size + AISP_PAGE - 1) & ~(uint64_t)(AISP_PAGE - 1);
    /* First fit; one guard page after every allocation catches overruns as
     * DART faults instead of silent corruption of the neighbour. */
    uint64_t cur = a->base;
    uint32_t pos = 0;
    for (; pos < a->count; pos++) {
        if (a->slot[pos].iova >= cur + size + AISP_GUARD)
            break;
        cur = a->slot[pos].iova + a->slot[pos].size + AISP_GUARD;
    }
    if (cur + size > a->limit || cur + size < cur)
        return AISP_E_NOMEM;
    memmove(&a->slot[pos + 1], &a->slot[pos], (a->count - pos) * sizeof(a->slot[0]));
    a->slot[pos].iova = cur;
    a->slot[pos].size = size;
    a->slot[pos].tag = tag;
    a->count++;
    *iova = cur;
    return AISP_OK;
}

int aisp_iova_free(struct aisp_iova_alloc *a, uint64_t iova, uint64_t *size, uint32_t *tag)
{
    for (uint32_t i = 0; i < a->count; i++) {
        if (a->slot[i].iova != iova)
            continue;
        if (size)
            *size = a->slot[i].size;
        if (tag)
            *tag = a->slot[i].tag;
        memmove(&a->slot[i], &a->slot[i + 1], (a->count - i - 1) * sizeof(a->slot[0]));
        a->count--;
        return AISP_OK;
    }
    return AISP_E_ARG;
}

/* ------------------------------------------------------ SHAREDMALLOC --- */
int aisp_sm_decode(const struct aisp_msg *req, struct aisp_sm_request *out)
{
    memset(out, 0, sizeof(*out));
    if (req->arg[0] == 0) {
        if (req->arg[1] == 0)
            return AISP_E_FORMAT;
        out->size = req->arg[1];
        for (unsigned i = 0; i < 8; i++) {
            uint8_t c = (uint8_t)(req->arg[2] >> (8 * (7 - i)));
            out->name[i] = (c >= 0x20 && c < 0x7f) ? (char)c : (c == 0 ? 0 : '?');
        }
        /* Big-endian packing puts short names after leading NULs. */
        size_t lead = 0;
        while (lead < 8 && out->name[lead] == 0)
            lead++;
        memmove(out->name, out->name + lead, 9 - lead);
        return AISP_OK;
    }
    if (req->arg[1] != 0 || req->arg[2] != 0)
        return AISP_E_FORMAT;
    out->is_free = true;
    out->iova = req->arg[0];
    return AISP_OK;
}

void aisp_sm_malloc_reply(uint64_t iova, uint32_t index, struct aisp_msg *rsp)
{
    /* macOS returns a surface index in arg2 (m1n1 trace); Asahi returns 0.
     * The caller chooses; the stage-2 driver passes 0 like Asahi. */
    memset(rsp, 0, sizeof(*rsp));
    rsp->arg[0] = iova | AISP_MSG_ACK;
    rsp->arg[2] = index;
}

void aisp_sm_free_reply(uint64_t iova, struct aisp_msg *rsp)
{
    memset(rsp, 0, sizeof(*rsp));
    rsp->arg[0] = iova | AISP_MSG_ACK;
}

/* ------------------------------------------------------ buffer exchange -- */
int aisp_bufx_pack(const struct aisp_buf_entry *e, uint32_t n, uint8_t *out, size_t cap,
                   size_t *written)
{
    size_t need = AISP_BUFX_HEADER_SIZE + (size_t)n * AISP_BUFX_ENTRY_SIZE;
    if (!e || !out || n == 0 || n > AISP_BUFX_MAX_ENTRIES || cap < need)
        return AISP_E_ARG;
    memset(out, 0, need);
    aisp_put64(out + 0x0, 0x1); /* list type */
    aisp_put64(out + 0x8, n);
    for (uint32_t i = 0; i < n; i++) {
        uint8_t *p = out + AISP_BUFX_HEADER_SIZE + (size_t)i * AISP_BUFX_ENTRY_SIZE;
        if (e[i].planes < 1 || e[i].planes > AISP_BUF_MAX_PLANES)
            return AISP_E_ARG;
        for (uint32_t k = 0; k < AISP_BUF_MAX_PLANES; k++) {
            if ((k < e[i].planes) != (e[i].iova[k] != 0))
                return AISP_E_ARG;
            aisp_put64(p + 8 * k, e[i].iova[k]);
            aisp_put32(p + 0x20 + 4 * k, k < e[i].planes ? AISP_BUF_PLANE_FLAG : 0);
        }
        aisp_put32(p + 0x30, e[i].planes);
        aisp_put32(p + 0x34, e[i].pool);
        aisp_put32(p + 0x38, e[i].tag);
    }
    if (written)
        *written = need;
    return AISP_OK;
}

void aisp_bufx_request(uint64_t cmd_iova, size_t written, struct aisp_msg *msg)
{
    memset(msg, 0, sizeof(*msg));
    msg->arg[0] = cmd_iova;
    msg->arg[1] = written > AISP_BUFX_MIN_MSG ? written : AISP_BUFX_MIN_MSG;
    msg->arg[2] = AISP_BUFX_FLAG_COMMAND;
}

int aisp_bufx_decode(const struct aisp_msg *req, const uint8_t *list, size_t len,
                     struct aisp_buf_entry *out, uint32_t cap, uint32_t *count, bool *rendered)
{
    if (!req || !list || !out || !count || !rendered)
        return AISP_E_ARG;
    if (req->arg[1] < AISP_BUFX_HEADER_SIZE || len < req->arg[1])
        return AISP_E_FORMAT;
    uint64_t n = aisp_get64(list + 0x8);
    if (n > (req->arg[1] - AISP_BUFX_HEADER_SIZE) / AISP_BUFX_ENTRY_SIZE || n > cap)
        return AISP_E_FORMAT;
    for (uint32_t i = 0; i < (uint32_t)n; i++) {
        const uint8_t *p = list + AISP_BUFX_HEADER_SIZE + (size_t)i * AISP_BUFX_ENTRY_SIZE;
        for (uint32_t k = 0; k < AISP_BUF_MAX_PLANES; k++)
            out[i].iova[k] = aisp_get64(p + 8 * k);
        out[i].planes = aisp_get32(p + 0x30);
        out[i].pool = aisp_get32(p + 0x34);
        out[i].tag = aisp_get32(p + 0x38);
    }
    *count = (uint32_t)n;
    *rendered = req->arg[2] == AISP_BUFX_FLAG_RENDER;
    return AISP_OK;
}

void aisp_bufx_reply(const struct aisp_msg *req, struct aisp_msg *rsp)
{
    memset(rsp, 0, sizeof(*rsp));
    rsp->arg[0] = req->arg[0] | AISP_MSG_ACK;
    rsp->arg[2] = AISP_BUFX_FLAG_ACK;
}

/* ------------------------------------------------------ DMA admission --- */
static bool page_range(uint64_t a, uint64_t size)
{
    return size != 0 && a + size > a && (a & (AISP_PAGE - 1)) == 0 && (size & (AISP_PAGE - 1)) == 0;
}

bool aisp_dma_translate(uint64_t ipa, uint64_t size, uint64_t *pa)
{
    if (!pa || !page_range(ipa, size))
        return false;
    if (ipa >= AISP_GUEST_LOW_IPA && ipa + size <= AISP_GUEST_LOW_IPA + AISP_GUEST_LOW_SIZE) {
        *pa = ipa - AISP_GUEST_LOW_IPA + AISP_GUEST_LOW_PA;
        return true;
    }
    if (ipa < AISP_GUEST_RAM_BASE || ipa + size > AISP_GUEST_RAM_END)
        return false;
    if (ipa < AISP_GUEST_LOW_PA + AISP_GUEST_LOW_SIZE && AISP_GUEST_LOW_PA < ipa + size)
        return false; /* alias backing of the low window */
    *pa = ipa;
    return true;
}

bool aisp_dma_segment_page(uint64_t pa, uint64_t size, const struct aisp_segment seg[2])
{
    if (!seg || !page_range(pa, size))
        return false;
    for (unsigned i = 0; i < 2; i++) {
        uint64_t s = seg[i].phys;
        uint64_t e = s + ((seg[i].size + AISP_PAGE - 1) & ~(uint64_t)(AISP_PAGE - 1));
        if (pa >= s && pa + size <= e)
            return true;
    }
    return false;
}

/* --------------------------------------------------------- MMIO windows -- */
int aisp_mmio_resolve(const struct aisp_mmio_window *w, uint32_t n, uint64_t isp_base,
                      uint64_t offset, uint64_t *window_offset)
{
    uint64_t pa = isp_base + offset;
    for (uint32_t i = 0; i < n; i++) {
        if (pa >= w[i].base && pa + 4 <= w[i].base + w[i].size) {
            if (window_offset)
                *window_offset = pa - w[i].base;
            return (int)i;
        }
    }
    return -1;
}
