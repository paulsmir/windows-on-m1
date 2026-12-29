/* SPDX-License-Identifier: MIT */
#include "dcp_table.h"

#include <string.h>

#define FOUR_GIB 0x100000000ull
#define PAGE (DCP_DART_PAGE - 1u)
#define ADDRESS_LIMIT (1ull << 48)

static const struct {
  const char *Name;
  const DCP_HW_ROW *Row;
} Rows[] = {
    {"dcpext,t8103", &DcpHwT8103External},
};

/* Highest register used in each block, plus its size. */
static const uint32_t MinimumSize[DcpBlockCount] = {
    [DcpBlockCpu] = 0x8840,
    [DcpBlockFirmwareDart] = 0x300,
    [DcpBlockDisplayDart] = 0x300,
};

static const DCP_HW_ROW *RowOf(const char *name) {
  uint32_t i, length = 0;

  while (length < DCP_TABLE_NAME && name[length] != 0)
    length++;
  if (length == DCP_TABLE_NAME)
    return NULL;
  for (i = length; i < DCP_TABLE_NAME; i++)
    if (name[i] != 0)
      return NULL;
  for (i = 0; i < sizeof(Rows) / sizeof(Rows[0]); i++)
    if (strcmp(Rows[i].Name, name) == 0)
      return Rows[i].Row;
  return NULL;
}

static bool Overlap(uint64_t a, uint64_t aSize, uint64_t b, uint64_t bSize) {
  return a < b + bSize && b < a + aSize;
}

static bool AreaOk(uint64_t base, uint64_t size, uint64_t minimum,
                   uint64_t alignment) {
  return base != 0 && base % alignment == 0 && base < ADDRESS_LIMIT &&
         size >= minimum && size != 0 && size <= 0x10000000u && size % 4u == 0;
}

static bool Inside(const DCP_TABLE_AREA *outer, const DCP_TABLE_AREA *inner) {
  return inner->Base >= outer->Base &&
         inner->Base + inner->Size <= outer->Base + outer->Size;
}

static bool HitsMemory(const DCP_TABLE *table, uint64_t base, uint64_t size) {
  uint32_t i;

  for (i = 0; i < table->Header->RangeCount; i++)
    if (Overlap(base, size, table->Ranges[i].Physical, table->Ranges[i].Size))
      return true;
  return false;
}

static DCP_TABLE_STATUS CheckAreas(const DCP_TABLE *table, uint32_t index) {
  const DCP_TABLE_PIPE *pipe = &table->Pipes[index];
  uint32_t i, j, k;

  for (i = 0; i < DcpBlockCount; i++) {
    if (!AreaOk(pipe->Block[i].Base, pipe->Block[i].Size, MinimumSize[i],
                0x1000u))
      return DcpTableArea;
    if (HitsMemory(table, pipe->Block[i].Base, pipe->Block[i].Size))
      return DcpTableMemory;
    for (k = 0; k <= index; k++)
      for (j = 0; j < DcpBlockCount; j++)
        if ((k != index || i != j) &&
            Overlap(pipe->Block[i].Base, pipe->Block[i].Size,
                    table->Pipes[k].Block[j].Base,
                    table->Pipes[k].Block[j].Size))
          return DcpTableArea;
  }
  /* The firmware is given these; it must never get at memory of Windows, nor
   * at the DARTs that hold it back.  A range may hold the firmware's own
   * processor (T8103 dispext0 reg[3]), but only all of it. */
  for (i = 0; i < pipe->RegisterCount; i++) {
    if (!AreaOk(pipe->Registers[i].Base, pipe->Registers[i].Size, 4u,
                DCP_DART_PAGE))
      return DcpTableArea;
    if (HitsMemory(table, pipe->Registers[i].Base, pipe->Registers[i].Size))
      return DcpTableMemory;
    for (k = 0; k < table->Header->PipeCount; k++)
      for (j = 0; j < DcpBlockCount; j++) {
        const DCP_TABLE_AREA *block = &table->Pipes[k].Block[j];

        if (Overlap(pipe->Registers[i].Base, pipe->Registers[i].Size,
                    block->Base, block->Size) &&
            (k != index || j != DcpBlockCpu ||
             !Inside(&pipe->Registers[i], block)))
          return DcpTableArea;
      }
  }
  return DcpTableOk;
}

static bool SpanOk(uint64_t first, uint64_t end) {
  return ((first | end) & PAGE) == 0 && first < end && end <= ADDRESS_LIMIT;
}

static DCP_TABLE_STATUS CheckFirmware(const DCP_TABLE *table,
                                      const DCP_TABLE_PIPE *pipe,
                                      const DCP_HW_ROW *row) {
  uint32_t i, j;

  if (pipe->SegmentCount == 0 ||
      pipe->SegmentCount > DCP_BACKEND_MAX_SEGMENTS ||
      pipe->RegisterCount > DCP_BACKEND_MAX_REGISTERS ||
      pipe->RegisterCount <= row->Pipe->ScratchRegister ||
      pipe->RegisterCount <= row->Pipe->DoorbellRegister ||
      pipe->LineCount == 0 || pipe->LineCount > DCP_TABLE_MAX_LINES)
    return DcpTableShape;
  if (!SpanOk(pipe->TableStart, pipe->TableEnd) || pipe->TableStart == 0 ||
      !SpanOk(pipe->FirmwareFirst, pipe->FirmwareEnd) ||
      !SpanOk(pipe->FrameFirst, pipe->FrameEnd) || pipe->FrameFirst == 0 ||
      ((pipe->FirmwareFirst | (pipe->FirmwareEnd - 1u)) & pipe->AddressBase) !=
          0)
    return DcpTableFirmware;
  if (HitsMemory(table, pipe->TableStart, pipe->TableEnd - pipe->TableStart))
    return DcpTableMemory;
  for (i = 0; i < pipe->SegmentCount; i++) {
    const DCP_TABLE_SEGMENT *s = &pipe->Segments[i];

    if (s->Size == 0 || s->Physical == 0 || s->Text > 1u ||
        ((s->Address | s->Physical | s->Size) & PAGE) != 0 ||
        s->Address >= ADDRESS_LIMIT || s->Physical >= ADDRESS_LIMIT ||
        s->Size > 0x10000000u ||
        Overlap(s->Address, s->Size, pipe->FirmwareFirst,
                pipe->FirmwareEnd - pipe->FirmwareFirst))
      return DcpTableFirmware;
    if (HitsMemory(table, s->Physical, s->Size))
      return DcpTableMemory;
    for (j = 0; j < i; j++)
      if (Overlap(s->Address, s->Size, pipe->Segments[j].Address,
                  pipe->Segments[j].Size) ||
          Overlap(s->Physical, s->Size, pipe->Segments[j].Physical,
                  pipe->Segments[j].Size))
        return DcpTableFirmware;
  }
  return DcpTableOk;
}

static DCP_TABLE_STATUS CheckPipe(const DCP_TABLE *table, uint32_t index) {
  const DCP_TABLE_PIPE *pipe = &table->Pipes[index];
  const DCP_HW_ROW *row = RowOf(pipe->Name);
  DCP_TABLE_STATUS status;

  if (index != 0 && pipe->Pipe <= pipe[-1].Pipe)
    return DcpTableShape;
  if (row == NULL)
    return DcpTableUnknown;
  status = CheckFirmware(table, pipe, row);
  return status != DcpTableOk ? status : CheckAreas(table, index);
}

static DCP_TABLE_STATUS CheckRanges(const DCP_TABLE *table) {
  uint32_t i, j;

  for (i = 0; i < table->Header->RangeCount; i++) {
    const DCP_TABLE_RANGE *r = &table->Ranges[i];

    if (r->Size == 0 || ((r->Guest | r->Physical | r->Size) & PAGE) != 0 ||
        r->Guest >= FOUR_GIB || r->Size > FOUR_GIB - r->Guest ||
        r->Physical == 0 || r->Physical >= ADDRESS_LIMIT ||
        (i != 0 && r->Guest < r[-1].Guest + r[-1].Size))
      return DcpTableMemory;
    for (j = 0; j < i; j++)
      if (Overlap(r->Physical, r->Size, table->Ranges[j].Physical,
                  table->Ranges[j].Size))
        return DcpTableMemory;
  }
  return DcpTableOk;
}

DCP_TABLE_STATUS DcpTableOpen(DCP_TABLE *table, const void *data,
                              size_t size) {
  const DCP_TABLE_HEADER *h = data;
  const uint8_t *bytes = data;
  DCP_TABLE_STATUS status;
  uint8_t sum = 0;
  uint32_t i;

  memset(table, 0, sizeof(*table));
  if (size < sizeof(*h) || h->Signature != DCP_TABLE_SIGNATURE ||
      h->Length < sizeof(*h) || h->Length > size)
    return DcpTableShape;
  for (i = 0; i < h->Length; i++)
    sum = (uint8_t)(sum + bytes[i]);
  if (sum != 0 || h->Version != DCP_TABLE_VERSION ||
      h->HeaderSize != sizeof(*h) || h->PipeSize != sizeof(DCP_TABLE_PIPE) ||
      h->RangeSize != sizeof(DCP_TABLE_RANGE) || h->PipeCount == 0 ||
      h->PipeCount > DCP_TABLE_MAX_PIPES ||
      h->RangeCount > DCP_TABLE_MAX_RANGES ||
      h->Length != sizeof(*h) + h->PipeCount * sizeof(DCP_TABLE_PIPE) +
                       h->RangeCount * sizeof(DCP_TABLE_RANGE))
    return DcpTableShape;
  table->Header = h;
  table->Pipes = (const DCP_TABLE_PIPE *)(const void *)(h + 1);
  table->Ranges =
      (const DCP_TABLE_RANGE *)(const void *)(table->Pipes + h->PipeCount);
  status = CheckRanges(table);
  for (i = 0; status == DcpTableOk && i < h->PipeCount; i++)
    status = CheckPipe(table, i);
  if (status != DcpTableOk)
    memset(table, 0, sizeof(*table));
  return status;
}

uint32_t DcpTableFind(const DCP_TABLE *table, uint64_t start,
                      uint32_t *block) {
  uint32_t i, j;

  for (i = 0; i < table->Header->PipeCount; i++) {
    const DCP_TABLE_PIPE *pipe = &table->Pipes[i];

    for (j = 0; j < DcpBlockCount; j++)
      if (start >= pipe->Block[j].Base &&
          start - pipe->Block[j].Base < pipe->Block[j].Size) {
        *block = j;
        return i;
      }
  }
  *block = DcpBlockCount;
  return table->Header->PipeCount;
}

void DcpTableConfig(const DCP_TABLE_PIPE *pipe, DCP_BACKEND_CONFIG *config) {
  uint32_t i;

  memset(config, 0, sizeof(*config));
  config->Row = RowOf(pipe->Name);
  config->AddressBase = pipe->AddressBase;
  config->TableStart = pipe->TableStart;
  config->TableEnd = pipe->TableEnd;
  config->FirmwareFirst = pipe->FirmwareFirst;
  config->FirmwareEnd = pipe->FirmwareEnd;
  config->FrameFirst = pipe->FrameFirst;
  config->FrameEnd = pipe->FrameEnd;
  config->SegmentCount = pipe->SegmentCount;
  for (i = 0; i < pipe->SegmentCount; i++) {
    config->Segments[i].Address = pipe->Segments[i].Address;
    config->Segments[i].Physical = pipe->Segments[i].Physical;
    config->Segments[i].Size = pipe->Segments[i].Size;
    config->Segments[i].Text = pipe->Segments[i].Text != 0;
  }
  config->RegisterCount = pipe->RegisterCount;
  for (i = 0; i < pipe->RegisterCount; i++) {
    config->Registers[i].Physical = pipe->Registers[i].Base;
    config->Registers[i].Size = pipe->Registers[i].Size;
  }
}

uint64_t DcpTableTranslate(const DCP_TABLE *table, uint64_t guest,
                           uint64_t size, uint64_t *physical) {
  uint32_t i;

  if (guest >= FOUR_GIB) {
    *physical = guest;
    return size;
  }
  for (i = 0; i < table->Header->RangeCount; i++) {
    const DCP_TABLE_RANGE *r = &table->Ranges[i];
    uint64_t offset = guest - r->Guest;

    if (guest < r->Guest || offset >= r->Size)
      continue;
    *physical = r->Physical + offset;
    return size < r->Size - offset ? size : r->Size - offset;
  }
  return 0;
}
