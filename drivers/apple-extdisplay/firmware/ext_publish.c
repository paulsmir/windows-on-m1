/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
#include "ext_publish.h"

enum { PortTable, PipeTable, Names, OwnerOnly };

static EXT_STATUS Build(int table, const EXT_INPUT *in, uint8_t *room,
                        size_t *length) {
  switch (table) {
  case PortTable:
    return ExtPortTable(in, room, EXT_TABLE_ROOM, length);
  case PipeTable:
    return ExtPipeTable(in, room, EXT_TABLE_ROOM, length);
  default:
    return ExtNames(in, table == Names, room, EXT_TABLE_ROOM, length);
  }
}

EXT_PUBLISHED ExtPublish(const EXT_INPUT *in, const EXT_ACPI *acpi,
                         uint8_t *room, EXT_STATUS *why) {
  size_t key[3], length = 0, installed = 0;
  int table;

  *why = ExtOk;
  if (!EXT_MARK_VALID(in->Mark) ||
      (EXT_MARK_PORTS(in->Mark) | EXT_MARK_PIPES(in->Mark)) == 0)
    return ExtPublishedNothing;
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
    return ExtPublishedAll;
  }
  while (installed != 0)
    (void)acpi->Remove(acpi->Context, key[--installed]);
  if (Build(OwnerOnly, in, room, &length) == ExtOk &&
      acpi->Install(acpi->Context, room, length, &key[0]) == 0)
    return ExtPublishedOwner;
  return ExtPublishedFailed;
}
