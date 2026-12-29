/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/* Hands the tables to ACPI: all of them, or only the word that names the
 * owner.  That word must be there as soon as m1n1 has left a port to Windows:
 * without it the ASL would offer the port to the driver for m1n1's set-up. */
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
  ExtPublishedOwner, /* only the owner word: no port, no pipe */
  ExtPublishedFailed /* not even that */
} EXT_PUBLISHED;

/* room: EXT_TABLE_ROOM bytes, 8-byte aligned.  *why: the first table that
 * could not be built (ExtOk: ACPI refused one). */
EXT_PUBLISHED ExtPublish(const EXT_INPUT *in, const EXT_ACPI *acpi,
                         uint8_t *room, EXT_STATUS *why);

#endif
