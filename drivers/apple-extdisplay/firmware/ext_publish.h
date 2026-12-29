/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/* Hands the tables to ACPI: all of them; without the pipes if these are not as
 * expected, for a port carries the network and must not depend on a monitor; or
 * none.  Whose a port is, the ASL asks the hypervisor itself (EXT_MARK_OFFSET):
 * a port of Windows without its tables is offered to nobody. */
#ifndef EXT_PUBLISH_H
#define EXT_PUBLISH_H

#include "ext_tables.h"

#define EXT_TABLE_ROOM 0x10000u

/* Both return 0 for success.  Install copies the table. */
typedef struct EXT_ACPI {
  int (*Install)(void *context, const uint8_t *table, size_t length,
                 size_t *key);
  int (*Remove)(void *context, size_t key);
  void *Context;
} EXT_ACPI;

typedef enum EXT_PUBLISHED {
  ExtPublishedNothing = 0, /* nothing here belongs to Windows */
  ExtPublishedAll,
  ExtPublishedPorts, /* the ports; the pipes stay unseen */
  ExtPublishedFailed /* no port, no pipe */
} EXT_PUBLISHED;

/* room: EXT_TABLE_ROOM bytes, 8-byte aligned.  *why: the first table that
 * could not be built (ExtOk: ACPI refused one). */
EXT_PUBLISHED ExtPublish(const EXT_INPUT *in, const EXT_ACPI *acpi,
                         uint8_t *room, EXT_STATUS *why);

#endif
