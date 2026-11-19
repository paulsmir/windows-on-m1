/* SPDX-License-Identifier: MIT */
/* D16: receipts on demand.  The last value of every receipt written while the driver runs
 * steady (between start and stop) is kept in memory instead of the registry; a publish writes
 * them all at once.  Start, stop and fault receipts, and the names in the always-list, still
 * go to the registry at once.  Pure C, no OS calls: the caller owns the arena and the lock. */
#ifndef BCM_RECEIPT_H
#define BCM_RECEIPT_H

#include "bcm_types.h"

#define BCM_RC_ENTRIES   1024u      /* distinct receipt names (today about 640) */
#define BCM_RC_SLOTS     2048u      /* open-addressing index, power of two, > 1.5 x entries */
#define BCM_RC_NAME_MAX  127u       /* UTF-16 units; longer names are not cached */
#define BCM_RC_ARENA     (128u * 1024u)

#define BCM_RC_OK        0
#define BCM_RC_FULL      (-1)       /* entry table or arena exhausted: write directly */
#define BCM_RC_BADNAME   (-2)       /* empty or too long: write directly */
#define BCM_RC_DETACHED  (-3)       /* bcm_rc_at: entry no longer cached (written directly) */

#define BCM_RC_T_DWORD   4u         /* REG_DWORD */
#define BCM_RC_T_BINARY  3u         /* REG_BINARY */

typedef struct bcm_rc_entry {
    uint32_t name_off, value_off, len, cap;
    uint16_t name_len, type;        /* type 0 = detached */
    uint32_t hash;
} bcm_rc_entry;

typedef struct bcm_rc {
    uint8_t *arena;
    uint32_t arena_len, used, count, dirty;
    uint16_t index[BCM_RC_SLOTS];   /* entry number + 1; 0 = empty */
    bcm_rc_entry ent[BCM_RC_ENTRIES];
} bcm_rc;

void bcm_rc_init(bcm_rc *c, uint8_t *arena, uint32_t arena_len);
/* Store the latest value of Name (NUL-terminated UTF-16).  On BCM_RC_FULL an existing entry
 * is detached, so a later publish never writes a stale value over a direct write. */
int bcm_rc_put(bcm_rc *c, const uint16_t *name, uint16_t type, const void *data, uint32_t len);
uint32_t bcm_rc_count(const bcm_rc *c);
uint32_t bcm_rc_dirty(const bcm_rc *c);  /* puts since the last bcm_rc_clean */
void bcm_rc_clean(bcm_rc *c);
/* Entry i (0 .. count-1): *name is NUL-terminated.  BCM_RC_DETACHED for a detached entry. */
int bcm_rc_at(const bcm_rc *c, uint32_t i, const uint16_t **name, uint16_t *type, const uint8_t **data,
              uint32_t *len);

/* Names written to the registry at once even while the driver runs steady: bench triggers the
 * driver consumes by writing 0 back (a cached 0 would leave the trigger set and fire it every
 * second), the publish handshake, and fault / stop records that must survive a crash. */
int bcm_receipt_always(const uint16_t *name);
uint32_t bcm_receipt_always_count(void);
const char *bcm_receipt_always_at(uint32_t i, int *is_prefix);

#endif
