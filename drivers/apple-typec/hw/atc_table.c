/* SPDX-License-Identifier: MIT */
#include "atc_table.h"

#include <string.h>

#define FOUR_GIB 0x100000000ull
#define PAGE (DCP_DART_PAGE - 1u)

typedef struct NAME_ROW {
  const char *Name;
  const void *Row;
} NAME_ROW;

static const NAME_ROW ControllerRows[] = {
    {"usbc,cd3217", &AxdHpmProfileCd321x},
};
static const NAME_ROW CrossbarRows[] = {
    {"atc-dpxbar,t8103", &AtcCrossbarT8103},
};
static const NAME_ROW DartRows[] = {
    {"dart,t8020", &DcpDartT8020},
};
/* One register layout is known of each of these. */
static const NAME_ROW BusRows[] = {{"i2c,t8101", ""}};
static const NAME_ROW PinRows[] = {{"gpio,t8101", ""}};
static const NAME_ROW UsbRows[] = {{"usb-drd,t8103", ""}};

/* Highest register used in each block, plus 4. */
static const uint32_t MinimumSize[AtcTableBlockCount] = {
    [AtcTableI2c] = 0x20,       [AtcTableUsb] = 0xcd44,
    [AtcTableCrossbar] = 0xc04, [AtcTablePins] = 0xa00,
    [AtcTablePipe] = 0x24,      [AtcTablePhyCore] = 0x2000c,
    [AtcTablePhyAxi] = 0x4,     [AtcTablePhyUsb2] = 0x20,
    [AtcTablePhyDp] = 0x4004,   [AtcTableDart0] = 0x300,
    [AtcTableDart1] = 0x300,
};

/* Terminated, and nothing after the end. */
static bool NameOk(const char *name) {
  uint32_t i, length = 0;

  while (length < ATC_TABLE_NAME && name[length] != 0)
    length++;
  if (length == 0 || length == ATC_TABLE_NAME)
    return false;
  for (i = length; i < ATC_TABLE_NAME; i++)
    if (name[i] != 0)
      return false;
  return true;
}

static const void *Find(const NAME_ROW *rows, size_t count, const char *name) {
  size_t i;

  if (!NameOk(name))
    return NULL;
  for (i = 0; i < count; i++)
    if (strcmp(rows[i].Name, name) == 0)
      return rows[i].Row;
  return NULL;
}
#define FIND(rows, name) Find(rows, sizeof(rows) / sizeof((rows)[0]), name)

bool AtcTableRows(const ATC_TABLE_PORT *port, ATC_PORT_ROWS *rows) {
  rows->Controller = FIND(ControllerRows, port->Controller);
  rows->Crossbar = FIND(CrossbarRows, port->Crossbar);
  rows->Dart = FIND(DartRows, port->Dart);
  return rows->Controller && rows->Crossbar && rows->Dart &&
         FIND(BusRows, port->Bus) && FIND(PinRows, port->Pins) &&
         FIND(UsbRows, port->Usb) && NameOk(port->Phy) &&
         atcphy_supported(port->Phy);
}

static bool Overlap(uint64_t a, uint64_t aSize, uint64_t b, uint64_t bSize) {
  return a < b + bSize && b < a + aSize;
}

/* The bus and the pins may serve several ports. */
static bool Shared(uint32_t block) {
  return block == AtcTableI2c || block == AtcTablePins;
}

static bool AreaOk(const ATC_TABLE_AREA *area, uint32_t minimum) {
  return area->Base != 0 && area->Base % 0x1000u == 0 &&
         area->Size >= minimum && area->Size <= 0x1000000u &&
         area->Size % 4u == 0 && area->Base < 1ull << 48;
}

static ATC_TABLE_STATUS CheckAreas(const ATC_TABLE *table, uint32_t index) {
  const ATC_TABLE_PORT *port = &table->Ports[index], *other;
  uint32_t i, j, k;

  for (i = 0; i < AtcTableBlockCount; i++)
    if (!AreaOk(&port->Block[i], MinimumSize[i]))
      return AtcTableArea;
  for (k = 0; k <= index; k++) {
    other = &table->Ports[k];
    if (other->Owner != AtcOwnerWindows)
      continue;
    for (i = 0; i < AtcTableBlockCount; i++)
      for (j = 0; j < AtcTableBlockCount; j++) {
        const ATC_TABLE_AREA *a = &port->Block[i], *b = &other->Block[j];

        if (k == index && i == j)
          continue;
        if (i == j && Shared(i) && a->Base == b->Base && a->Size == b->Size)
          continue;
        if (Overlap(a->Base, a->Size, b->Base, b->Size))
          return AtcTableArea;
      }
  }
  /* A device must not reach its own registers, or those of another port. */
  for (i = 0; i < AtcTableBlockCount; i++)
    for (j = 0; j < table->Header->RangeCount; j++)
      if (Overlap(port->Block[i].Base, port->Block[i].Size,
                  table->Ranges[j].Physical, table->Ranges[j].Size))
        return AtcTableMemory;
  return AtcTableOk;
}

static ATC_TABLE_STATUS CheckTunables(const ATC_TABLE *table,
                                      const ATC_TABLE_PORT *port) {
  uint32_t i, j;

  for (i = 0; i < AtcTunableCount; i++) {
    const ATC_TABLE_SLICE *slice = &port->Tunables[i];
    uint64_t size =
        port->Block[i == AtcTunableAxi ? AtcTablePhyAxi : AtcTablePhyCore].Size;

    if (slice->First > table->Header->TunableCount ||
        slice->Count > table->Header->TunableCount - slice->First)
      return AtcTableTuning;
    for (j = 0; j < slice->Count; j++) {
      const struct atcphy_tunable_entry *t =
          &table->Tunables[slice->First + j];

      if (t->offset % 4u != 0 || (uint64_t)t->offset + 4u > size ||
          (t->value & ~t->mask) != 0)
        return AtcTableTuning;
    }
  }
  /* Never start a PHY without its calibration. */
  return port->Tunables[AtcTunableAxi].Count != 0 &&
                 port->Tunables[AtcTunableCommonA].Count != 0
             ? AtcTableOk
             : AtcTableTuning;
}

static ATC_TABLE_STATUS CheckPort(const ATC_TABLE *table, uint32_t index) {
  const ATC_TABLE_PORT *port = &table->Ports[index];
  ATC_TABLE_STATUS status;
  ATC_PORT_ROWS rows;
  uint32_t i, j;

  if (index != 0 && port->Port <= port[-1].Port)
    return AtcTableShape;
  if (port->Owner == AtcOwnerHypervisor)
    return AtcTableOk; /* nothing else of the row is used */
  if (port->Owner != AtcOwnerWindows)
    return AtcTableOwner;
  if (!AtcTableRows(port, &rows))
    return AtcTableUnknown;
  if (port->PinCount == 0 || port->PinCount > 512u ||
      port->Pin >= port->PinCount || port->PinGroup > 6u ||
      port->Address < 8u || port->Address > 0x77u)
    return AtcTablePinError;
  for (i = 0; i < index; i++) {
    const ATC_TABLE_PORT *other = &table->Ports[i];

    if (other->Owner != AtcOwnerWindows)
      continue;
    if (other->Block[AtcTableI2c].Base == port->Block[AtcTableI2c].Base &&
        other->Address == port->Address)
      return AtcTablePinError;
    if (other->Block[AtcTablePins].Base == port->Block[AtcTablePins].Base &&
        other->Pin == port->Pin && other->PinGroup != port->PinGroup)
      return AtcTablePinError;
  }
  for (i = 0; i < ATC_TABLE_MAX_PIPES; i++) {
    if (port->PipeInput[i] == ATC_TABLE_NO_INPUT)
      continue;
    if (port->PipeInput[i] >= rows.Crossbar->Inputs)
      return AtcTableUnknown;
    for (j = 0; j < i; j++)
      if (port->PipeInput[j] == port->PipeInput[i])
        return AtcTableUnknown;
  }
  if (port->DartStream[0] >= 16u || port->DartStream[1] >= 16u ||
      table->Header->RangeCount == 0)
    return AtcTableMemory;
  status = CheckAreas(table, index);
  return status != AtcTableOk ? status : CheckTunables(table, port);
}

static ATC_TABLE_STATUS CheckRanges(const ATC_TABLE *table) {
  uint32_t i, j;

  for (i = 0; i < table->Header->RangeCount; i++) {
    const ATC_TABLE_RANGE *r = &table->Ranges[i];

    if (r->Size == 0 || ((r->Guest | r->Physical | r->Size) & PAGE) != 0 ||
        r->Guest >= FOUR_GIB || r->Size > FOUR_GIB - r->Guest ||
        r->Physical == 0 || r->Physical >= 1ull << 48 ||
        (i != 0 && r->Guest < r[-1].Guest + r[-1].Size))
      return AtcTableMemory;
    for (j = 0; j < i; j++)
      if (Overlap(r->Physical, r->Size, table->Ranges[j].Physical,
                  table->Ranges[j].Size))
        return AtcTableMemory;
  }
  return AtcTableOk;
}

ATC_TABLE_STATUS AtcTableOpen(ATC_TABLE *table, const void *data, size_t size) {
  const ATC_TABLE_HEADER *h = data;
  const uint8_t *bytes = data;
  ATC_TABLE_STATUS status;
  uint8_t sum = 0;
  size_t i;

  memset(table, 0, sizeof(*table));
  if (size < sizeof(*h) || h->Signature != ATC_TABLE_SIGNATURE ||
      h->Length < sizeof(*h) || h->Length > size)
    return AtcTableShape;
  for (i = 0; i < h->Length; i++)
    sum = (uint8_t)(sum + bytes[i]);
  if (sum != 0 || h->Version != ATC_TABLE_VERSION ||
      h->HeaderSize != sizeof(*h) || h->PortSize != sizeof(ATC_TABLE_PORT) ||
      h->RangeSize != sizeof(ATC_TABLE_RANGE) ||
      h->TunableSize != sizeof(struct atcphy_tunable_entry) ||
      h->PortCount == 0 || h->PortCount > ATC_TABLE_MAX_PORTS ||
      h->RangeCount > ATC_TABLE_MAX_RANGES || h->TunableCount > 4096u ||
      h->Length != sizeof(*h) + h->PortCount * sizeof(ATC_TABLE_PORT) +
                       h->RangeCount * sizeof(ATC_TABLE_RANGE) +
                       h->TunableCount * sizeof(struct atcphy_tunable_entry))
    return AtcTableShape;
  table->Header = h;
  table->Ports = (const ATC_TABLE_PORT *)(const void *)(h + 1);
  table->Ranges =
      (const ATC_TABLE_RANGE *)(const void *)(table->Ports + h->PortCount);
  table->Tunables = (const struct atcphy_tunable_entry *)(const void *)(
      table->Ranges + h->RangeCount);
  status = CheckRanges(table);
  for (i = 0; status == AtcTableOk && i < h->PortCount; i++)
    status = CheckPort(table, (uint32_t)i);
  if (status != AtcTableOk)
    memset(table, 0, sizeof(*table));
  return status;
}

const ATC_TABLE_PORT *AtcTableFindUsb(const ATC_TABLE *table, uint64_t base) {
  uint32_t i;

  for (i = 0; table->Header != NULL && i < table->Header->PortCount; i++)
    if (table->Ports[i].Block[AtcTableUsb].Base == base)
      return &table->Ports[i];
  return NULL;
}

void AtcTableTunables(const ATC_TABLE *table, const ATC_TABLE_PORT *port,
                      struct atcphy_tunables *out) {
  struct atcphy_tunable_set *set[AtcTunableCount] = {
      [AtcTunableAxi] = &out->axi2af,
      [AtcTunableCommonA] = &out->common_a,
      [AtcTunableCommonB] = &out->common_b,
      [AtcTunableUsb3Lane0] = &out->lane_usb3[0],
      [AtcTunableUsb3Lane1] = &out->lane_usb3[1],
      [AtcTunableDpLane0] = &out->lane_dp[0],
      [AtcTunableDpLane1] = &out->lane_dp[1],
      [AtcTunableUsb4Lane0] = &out->lane_usb4[0],
      [AtcTunableUsb4Lane1] = &out->lane_usb4[1],
  };
  uint32_t i;

  for (i = 0; i < AtcTunableCount; i++) {
    set[i]->entries = table->Tunables + port->Tunables[i].First;
    set[i]->count = port->Tunables[i].Count;
  }
}

uint64_t AtcTableTranslate(const ATC_TABLE *table, uint64_t guest,
                           uint64_t size, uint64_t *physical) {
  uint32_t i;

  for (i = 0; i < table->Header->RangeCount; i++) {
    const ATC_TABLE_RANGE *r = &table->Ranges[i];
    uint64_t offset = guest - r->Guest;

    if (guest < r->Guest || offset >= r->Size)
      continue;
    *physical = r->Physical + offset;
    return size < r->Size - offset ? size : r->Size - offset;
  }
  return 0;
}
