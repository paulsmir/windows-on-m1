/* SPDX-License-Identifier: MIT */
/* D16: receipts on demand - see bcm_receipt.h. */
#include "bcm_receipt.h"

#include <string.h>

static uint32_t bcm_rc_align(uint32_t v)
{
    return (v + 7u) & ~7u;
}

static uint32_t bcm_rc_namelen(const uint16_t *name)
{
    uint32_t n = 0;
    while (n <= BCM_RC_NAME_MAX && name[n])
        n++;
    return n;
}

static uint32_t bcm_rc_hash(const uint16_t *name, uint32_t n)
{
    uint32_t h = 2166136261u, i;
    for (i = 0; i < n; i++) {
        h ^= name[i];
        h *= 16777619u;
    }
    return h;
}

void bcm_rc_init(bcm_rc *c, uint8_t *arena, uint32_t arena_len)
{
    memset(c, 0, sizeof(*c));
    c->arena = arena;
    c->arena_len = arena ? arena_len : 0u;
}

static int bcm_rc_alloc(bcm_rc *c, uint32_t len, uint32_t *off)
{
    uint32_t need = bcm_rc_align(len ? len : 1u);
    if (!c->arena || need > c->arena_len - c->used)
        return BCM_RC_FULL;
    *off = c->used;
    c->used += need;
    return BCM_RC_OK;
}

static int bcm_rc_same(const bcm_rc *c, const bcm_rc_entry *e, const uint16_t *name, uint32_t n, uint32_t h)
{
    return e->hash == h && e->name_len == n &&
           memcmp(c->arena + e->name_off, name, (size_t)n * sizeof(uint16_t)) == 0;
}

int bcm_rc_put(bcm_rc *c, const uint16_t *name, uint16_t type, const void *data, uint32_t len)
{
    uint32_t n, h, slot, probe, off, noff;
    bcm_rc_entry *e;
    if (!name || !c->arena)
        return BCM_RC_FULL;
    n = bcm_rc_namelen(name);
    if (n == 0 || n > BCM_RC_NAME_MAX)
        return BCM_RC_BADNAME;
    h = bcm_rc_hash(name, n);
    slot = h & (BCM_RC_SLOTS - 1u);
    for (probe = 0; probe < BCM_RC_SLOTS; probe++, slot = (slot + 1u) & (BCM_RC_SLOTS - 1u)) {
        uint16_t k = c->index[slot];
        if (!k)
            break;
        e = &c->ent[k - 1u];
        if (!bcm_rc_same(c, e, name, n, h))
            continue;
        if (len > e->cap) {
            if (bcm_rc_alloc(c, len, &off) != BCM_RC_OK) {
                e->type = 0;              /* detached: never published again */
                return BCM_RC_FULL;
            }
            e->value_off = off;
            e->cap = bcm_rc_align(len ? len : 1u);
        }
        if (len)
            memcpy(c->arena + e->value_off, data, len);
        e->len = len;
        e->type = type;
        c->dirty++;
        return BCM_RC_OK;
    }
    if (probe == BCM_RC_SLOTS || c->count >= BCM_RC_ENTRIES)
        return BCM_RC_FULL;
    if (bcm_rc_alloc(c, (n + 1u) * (uint32_t)sizeof(uint16_t), &noff) != BCM_RC_OK)
        return BCM_RC_FULL;
    if (bcm_rc_alloc(c, len, &off) != BCM_RC_OK) {
        c->used = noff;                   /* give the name space back */
        return BCM_RC_FULL;
    }
    memcpy(c->arena + noff, name, (size_t)n * sizeof(uint16_t));
    memset(c->arena + noff + (size_t)n * sizeof(uint16_t), 0, sizeof(uint16_t));
    if (len)
        memcpy(c->arena + off, data, len);
    e = &c->ent[c->count];
    e->name_off = noff;
    e->name_len = (uint16_t)n;
    e->value_off = off;
    e->len = len;
    e->cap = bcm_rc_align(len ? len : 1u);
    e->type = type;
    e->hash = h;
    c->count++;
    c->index[slot] = (uint16_t)c->count;
    c->dirty++;
    return BCM_RC_OK;
}

uint32_t bcm_rc_count(const bcm_rc *c)
{
    return c->count;
}

uint32_t bcm_rc_dirty(const bcm_rc *c)
{
    return c->dirty;
}

void bcm_rc_clean(bcm_rc *c)
{
    c->dirty = 0;
}

int bcm_rc_at(const bcm_rc *c, uint32_t i, const uint16_t **name, uint16_t *type, const uint8_t **data,
              uint32_t *len)
{
    const bcm_rc_entry *e;
    if (i >= c->count)
        return BCM_RC_FULL;
    e = &c->ent[i];
    *name = (const uint16_t *)(const void *)(c->arena + e->name_off);
    *type = e->type;
    *data = c->arena + e->value_off;
    *len = e->len;
    return e->type ? BCM_RC_OK : BCM_RC_DETACHED;
}

/* The reviewed always-list (tests/test_wifi_bt_receipts_d16.py compares it with its own copy;
 * no silent growth).  Prefix entries end in '*'. */
static const char *const bcm_receipt_always_list[] = {
    /* bench triggers consumed by writing 0 back, and the publish handshake */
    "DropLinkNow", "FaultInjectIoctlTimeout", "ScanSelfNow", "ReceiptNow", "ReceiptGen", "ReceiptWrites",
    "ReceiptCacheFull", "LiveReceipts",
    /* faults: firmware trap record, device gone, ioctl fault, firmware halt, the stall snapshot */
    "FwTrap*", "DeviceGone*", "PrevFwTrap*", "IoctlFaultDue", "IoctlFaultDueSource", "IoctlTimeoutRun",
    "MbFwHalt", "StallSnap", "StallSnap2", "StallSnapAtMs", "StallOutAtSnap", "RecoverStopReset",
    /* stop record (also carried to the next start as Prev*) */
    "WlanD0ExitTarget", "StopReaders", "QuiesceChip", "ReleaseAfterDx", "ReleaseBmeOff", "StopPlan",
    "StopResetPath", "StopResetUsed", "FlrStatus", "FlrUs", "WdResetStatus", "WdResetChipOk",
};

#define BCM_ALWAYS_N (sizeof(bcm_receipt_always_list) / sizeof(bcm_receipt_always_list[0]))

uint32_t bcm_receipt_always_count(void)
{
    return (uint32_t)BCM_ALWAYS_N;
}

const char *bcm_receipt_always_at(uint32_t i, int *is_prefix)
{
    const char *s;
    size_t l;
    if (i >= BCM_ALWAYS_N)
        return NULL;
    s = bcm_receipt_always_list[i];
    l = strlen(s);
    if (is_prefix)
        *is_prefix = l && s[l - 1] == '*';
    return s;
}

int bcm_receipt_always(const uint16_t *name)
{
    uint32_t i;
    if (!name)
        return 0;
    for (i = 0; i < BCM_ALWAYS_N; i++) {
        const char *s = bcm_receipt_always_list[i];
        uint32_t k = 0;
        for (;;) {
            if (s[k] == '*' && s[k + 1] == '\0')
                return 1;                 /* prefix matched */
            if (s[k] == '\0') {
                if (name[k] == 0)
                    return 1;             /* exact */
                break;
            }
            if (name[k] != (uint16_t)(unsigned char)s[k])
                break;
            k++;
        }
    }
    return 0;
}
