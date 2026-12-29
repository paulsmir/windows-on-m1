/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dcp_table.h"

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                  \
      abort();                                                                 \
    }                                                                          \
  } while (0)

static struct {
  DCP_TABLE_HEADER H;
  DCP_TABLE_PIPE P[2];
  DCP_TABLE_RANGE R[2];
} T, Good;
static DCP_TABLE Table;

static DCP_TABLE_STATUS Open(void) {
  uint8_t sum = 0;

  T.H.Checksum = 0;
  for (size_t i = 0; i < sizeof(T); i++)
    sum = (uint8_t)(sum + ((const uint8_t *)&T)[i]);
  T.H.Checksum = (uint8_t)-sum;
  return DcpTableOpen(&Table, &T, sizeof(T));
}

static void Make(void) {
  memset(&T, 0, sizeof(T));
  T.H.Signature = DCP_TABLE_SIGNATURE;
  T.H.Length = sizeof(T);
  T.H.Version = DCP_TABLE_VERSION;
  T.H.HeaderSize = sizeof(T.H);
  T.H.PipeCount = 2;
  T.H.PipeSize = sizeof(T.P[0]);
  T.H.RangeCount = 2;
  T.H.RangeSize = sizeof(T.R[0]);
  for (uint32_t n = 0; n < 2; n++) {
    DCP_TABLE_PIPE *p = &T.P[n];
    uint64_t base = 0x270000000ull + n * 0x100000000ull;

    p->Pipe = 1 + n;
    strcpy(p->Name, "dcpext,t8103");
    p->LineCount = 2;
    p->SegmentCount = 2;
    p->RegisterCount = 7;
    p->AddressBase = 0xf00000000ull;
    p->TableStart = 0x9e0000000ull + n * 0x10000000ull;
    p->TableEnd = p->TableStart + 0x20000;
    p->FirmwareFirst = 0x10000000;
    p->FirmwareEnd = 0x20000000;
    p->FrameFirst = 0x4000;
    p->FrameEnd = 0xfc000000;
    p->Block[DcpBlockCpu] = (DCP_TABLE_AREA){base + 0xe400000, 0x10000};
    p->Block[DcpBlockFirmwareDart] = (DCP_TABLE_AREA){base + 0xe30c000, 0x4000};
    p->Block[DcpBlockDisplayDart] = (DCP_TABLE_AREA){base + 0xd304000, 0x4000};
    p->Segments[0] =
        (DCP_TABLE_SEGMENT){0, p->TableStart + 0x2000000, 0x8000, 1};
    p->Segments[1] =
        (DCP_TABLE_SEGMENT){0x2000000, p->TableStart + 0x3000000, 0x8000, 0};
    for (uint32_t i = 0; i < 7; i++)
      p->Registers[i] = (DCP_TABLE_AREA){base + i * 0x1000000, 0x4000};
  }
  T.R[0] = (DCP_TABLE_RANGE){0x4000, 0x840000000ull, 0x10000};
  T.R[1] = (DCP_TABLE_RANGE){0x80000000, 0x850000000ull, 0x100000};
  Good = T;
}

#define BAD(change, expected)                                                  \
  do {                                                                         \
    T = Good;                                                                  \
    change;                                                                    \
    CHECK(Open() == (expected));                                               \
    CHECK(Table.Header == NULL);                                               \
  } while (0)

int main(void) {
  DCP_BACKEND_CONFIG c;
  uint64_t physical;
  uint32_t block;

  Make();
  CHECK(Open() == DcpTableOk && Table.Header == &T.H);

  /* Lengths, sizes, versions. */
  for (size_t n = 0; n < sizeof(T); n++)
    CHECK(DcpTableOpen(&Table, &T, n) == DcpTableShape);
  T = Good;
  (void)Open();
  for (size_t n = 0; n < sizeof(T); n++) { /* any damaged byte */
    ((uint8_t *)&T)[n] ^= 0x10;
    CHECK(DcpTableOpen(&Table, &T, sizeof(T)) == DcpTableShape);
    ((uint8_t *)&T)[n] ^= 0x10;
  }
  BAD(T.H.Signature++, DcpTableShape);
  BAD(T.H.Length -= 24, DcpTableShape);
  BAD(T.H.Length += 24, DcpTableShape);
  BAD(T.H.Version++, DcpTableShape);
  BAD(T.H.HeaderSize++, DcpTableShape);
  BAD(T.H.PipeSize += 8, DcpTableShape);
  BAD(T.H.RangeSize += 8, DcpTableShape);
  BAD(T.H.PipeCount = 0, DcpTableShape);
  BAD(T.H.PipeCount = 0x80000000u, DcpTableShape);
  BAD(T.H.RangeCount = 0x80000000u, DcpTableShape);
  BAD(T.P[1].Pipe = 1, DcpTableShape);

  /* Names. */
  BAD(T.P[0].Name[0] = 'x', DcpTableUnknown);
  BAD(T.P[0].Name[20] = 'x', DcpTableUnknown);
  BAD(memset(T.P[0].Name, 'x', DCP_TABLE_NAME), DcpTableUnknown);

  /* Firmware and address ranges. */
  BAD(T.P[0].SegmentCount = 0, DcpTableShape);
  BAD(T.P[0].SegmentCount = DCP_BACKEND_MAX_SEGMENTS + 1, DcpTableShape);
  BAD(T.P[0].RegisterCount = DCP_BACKEND_MAX_REGISTERS + 1, DcpTableShape);
  BAD(T.P[0].RegisterCount = 6, DcpTableShape);
  BAD(T.P[0].LineCount = 0, DcpTableShape);
  BAD(T.P[0].LineCount = DCP_TABLE_MAX_LINES + 1, DcpTableShape);
  BAD(T.P[0].TableEnd = T.P[0].TableStart, DcpTableFirmware);
  BAD(T.P[0].TableStart += 0x1000, DcpTableFirmware);
  BAD(T.P[0].TableStart = 0, DcpTableFirmware);
  BAD(T.P[0].FirmwareEnd = 0, DcpTableFirmware);
  BAD(T.P[0].FirmwareFirst = 0x2000000, DcpTableFirmware);
  BAD(T.P[0].FirmwareEnd = 0x100004000, DcpTableFirmware);
  BAD(T.P[0].FrameFirst = 0, DcpTableFirmware);
  BAD(T.P[0].FrameEnd = 1ull << 60, DcpTableFirmware);
  BAD(T.P[0].Segments[1].Size = 0, DcpTableFirmware);
  BAD(T.P[0].Segments[1].Physical = 0, DcpTableFirmware);
  BAD(T.P[0].Segments[1].Address += 0x1000, DcpTableFirmware);
  BAD(T.P[0].Segments[1].Address = 0x4000, DcpTableFirmware);
  BAD(T.P[0].Segments[1].Physical = T.P[0].Segments[0].Physical,
      DcpTableFirmware);
  BAD(T.P[0].Segments[1].Text = 2, DcpTableFirmware);
  BAD(T.P[0].Segments[1].Physical = T.R[1].Physical, DcpTableMemory);
  BAD((T.P[0].TableStart = T.R[1].Physical,
       T.P[0].TableEnd = T.R[1].Physical + 0x4000),
      DcpTableMemory);

  /* Registers. */
  for (uint32_t i = 0; i < DcpBlockCount; i++) {
    BAD(T.P[0].Block[i].Base = 0, DcpTableArea);
    BAD(T.P[0].Block[i].Base += 0x400, DcpTableArea);
    BAD(T.P[0].Block[i].Size = 0x200, DcpTableArea);
    BAD(T.P[1].Block[i] = T.P[0].Block[i], DcpTableArea);
    BAD(T.P[0].Block[i] = T.P[0].Block[(i + 1) % DcpBlockCount], DcpTableArea);
    BAD(T.P[0].Block[i].Base = T.R[1].Physical, DcpTableMemory);
    /* The firmware must not reach a DART, also not that of another pipe. */
    BAD(T.P[0].Registers[3].Base = T.P[1].Block[i].Base & ~0x3fffull,
        DcpTableArea);
    BAD(T.P[1].Registers[3].Base = T.P[0].Block[i].Base & ~0x3fffull,
        DcpTableArea);
  }
  /* A register range of the firmware may hold the pipe's own processor, as a
   * whole: J313 dispext0 reg[3] 0x271800000+0x800000 with the block of dcpext
   * at 0x271c00000.  Not a DART inside it, and not a part of the block. */
  T = Good;
  T.P[0].Block[DcpBlockCpu] = (DCP_TABLE_AREA){0x271c00000ull, 0x6c000};
  T.P[0].Registers[3] = (DCP_TABLE_AREA){0x271800000ull, 0x800000};
  CHECK(Open() == DcpTableOk);
  T.P[0].Block[DcpBlockDisplayDart].Base = 0x271804000ull;
  CHECK(Open() == DcpTableArea);
  T = Good;
  T.P[0].Block[DcpBlockCpu] = (DCP_TABLE_AREA){0x271c00000ull, 0x6c000};
  T.P[0].Registers[3] = (DCP_TABLE_AREA){0x271800000ull, 0x404000};
  CHECK(Open() == DcpTableArea);
  T = Good;
  T.P[0].Block[DcpBlockCpu] = (DCP_TABLE_AREA){0x271c00000ull, 0x6c000};
  T.P[1].Registers[3] = (DCP_TABLE_AREA){0x271800000ull, 0x800000};
  CHECK(Open() == DcpTableArea);
  BAD(T.P[0].Registers[6].Size = 0, DcpTableArea);
  BAD(T.P[0].Registers[6].Base += 0x1000, DcpTableArea);
  BAD(T.P[0].Registers[6].Base = T.R[0].Physical, DcpTableMemory);

  /* Memory. */
  BAD(T.R[0].Size = 0, DcpTableMemory);
  BAD(T.R[0].Physical = 0, DcpTableMemory);
  BAD(T.R[0].Guest += 0x1000, DcpTableMemory);
  BAD(T.R[1].Guest = 0x8000, DcpTableMemory);
  BAD(T.R[1].Size = 0x90000000, DcpTableMemory);
  BAD(T.R[1].Physical = T.R[0].Physical, DcpTableMemory);

  T = Good;
  CHECK(Open() == DcpTableOk);
  CHECK(DcpTableTranslate(&Table, 0x5000, 0x100, &physical) == 0x100 &&
        physical == 0x840001000ull);
  CHECK(DcpTableTranslate(&Table, 0x5000, 0x100000, &physical) == 0xf000);
  CHECK(DcpTableTranslate(&Table, 0x3fff, 1, &physical) == 0);
  CHECK(DcpTableTranslate(&Table, 0x14000, 1, &physical) == 0);
  CHECK(DcpTableTranslate(&Table, 0x800000000ull, 0x9000, &physical) ==
            0x9000 &&
        physical == 0x800000000ull);
  for (uint32_t n = 0; n < 2; n++)
    for (uint32_t i = 0; i < DcpBlockCount; i++) {
      const DCP_TABLE_AREA *a = &T.P[n].Block[i];

      CHECK(DcpTableFind(&Table, a->Base, &block) == n && block == i);
      CHECK(DcpTableFind(&Table, a->Base + a->Size - 1, &block) == n);
      CHECK(DcpTableFind(&Table, a->Base + a->Size, &block) == 2 &&
            block == DcpBlockCount);
      CHECK(DcpTableFind(&Table, a->Base - 1, &block) == 2);
    }

  DcpTableConfig(&Table.Pipes[1], &c);
  CHECK(c.Row == &DcpHwT8103External && c.AddressBase == 0xf00000000ull);
  CHECK(c.TableStart == T.P[1].TableStart && c.TableEnd == T.P[1].TableEnd);
  CHECK(c.FirmwareFirst == 0x10000000 && c.FirmwareEnd == 0x20000000);
  CHECK(c.FrameFirst == 0x4000 && c.FrameEnd == 0xfc000000);
  CHECK(c.SegmentCount == 2 && c.Segments[0].Text && !c.Segments[1].Text &&
        c.Segments[1].Address == 0x2000000 && c.Segments[1].Size == 0x8000 &&
        c.Segments[1].Physical == T.P[1].Segments[1].Physical);
  CHECK(c.RegisterCount == 7 &&
        c.Registers[6].Physical == T.P[1].Registers[6].Base &&
        c.Registers[6].Size == 0x4000);
  printf("OK\n");
  return 0;
}
