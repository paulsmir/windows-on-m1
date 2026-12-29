/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
#include "ext_publish.h"

enum { PortTable, PipeTable, Names };

static EXT_STATUS Build(int table, const EXT_INPUT *in, uint8_t *room,
                        size_t *length) {
  switch (table) {
  case PortTable:
    return ExtPortTable(in, room, EXT_TABLE_ROOM, length);
  case PipeTable:
    return ExtPipeTable(in, room, EXT_TABLE_ROOM, length);
  default:
    return ExtNames(in, room, EXT_TABLE_ROOM, length);
  }
}

/* All tables for the mark in *in, or none. */
static int PublishAll(const EXT_INPUT *in, const EXT_ACPI *acpi, uint8_t *room,
                      EXT_STATUS *why) {
  size_t key[3], length = 0, installed = 0;
  int table;

  /* The names come last: the ASL shows the devices only with them. */
  for (table = PortTable; table <= Names; table++) {
    *why = Build(table, in, room, &length);
    if (*why == ExtNotOurs) /* only ports, or only pipes */
      continue;
    if (*why != ExtOk ||
        acpi->Install(acpi->Context, room, length, &key[installed]) != 0)
      break;
    installed++;
  }
  if (table > Names) {
    *why = ExtOk;
    return 1;
  }
  while (installed != 0)
    (void)acpi->Remove(acpi->Context, key[--installed]);
  return 0;
}

EXT_PUBLISHED ExtPublish(const EXT_INPUT *in, const EXT_ACPI *acpi,
                         uint8_t *room, EXT_STATUS *why) {
  EXT_INPUT ports = *in;
  EXT_STATUS again;

  *why = ExtOk;
  if (!EXT_MARK_VALID(in->Mark) ||
      (EXT_MARK_PORTS(in->Mark) | EXT_MARK_PIPES(in->Mark)) == 0)
    return ExtPublishedNothing;
  if (PublishAll(in, acpi, room, why))
    return ExtPublishedAll;
  ports.Mark = in->Mark & ~EXT_MARK_PIPE_BITS;
  if (ports.Mark != in->Mark && EXT_MARK_PORTS(in->Mark) != 0 &&
      PublishAll(&ports, acpi, room, &again))
    return ExtPublishedPorts;
  return ExtPublishedFailed;
}
