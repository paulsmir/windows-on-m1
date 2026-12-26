/* SPDX-License-Identifier: MIT */
/*
 * The machine's display pipes as the firmware describes them: ACPI table
 * "APDP".  The firmware builds it from the Apple device tree and from what the
 * boot stage has reserved; the driver holds no address of its own.
 *
 * Layout, little endian, without gaps:
 *   DCP_TABLE_HEADER
 *   DCP_TABLE_PIPE   [PipeCount]     ascending Pipe
 *   DCP_TABLE_RANGE  [RangeCount]    ascending Guest
 *
 * In the resources of the display adapter a pipe has one memory row for each
 * block that is not shared, and LineCount interrupt rows directly behind the
 * row of its DcpBlockCpu block.
 *
 * A table that is incomplete or contradicts itself is refused as a whole.
 */
#ifndef DCP_TABLE_H
#define DCP_TABLE_H

#include "dcp_backend.h"

#define DCP_TABLE_SIGNATURE 0x50445041u /* "APDP" */
#define DCP_TABLE_VERSION 1u
#define DCP_TABLE_NAME 24u
#define DCP_TABLE_MAX_PIPES 7u /* target 0 is the internal panel */
#define DCP_TABLE_MAX_RANGES 64u
#define DCP_TABLE_MAX_LINES 4u

typedef struct DCP_TABLE_HEADER {
  uint32_t Signature; /* the usual 36 bytes of an ACPI table */
  uint32_t Length;
  uint8_t Revision;
  uint8_t Checksum;
  uint8_t Oem[26];
  uint16_t Version;
  uint16_t HeaderSize;
  uint32_t PipeCount;
  uint32_t PipeSize;
  uint32_t RangeCount;
  uint32_t RangeSize;
  uint32_t Reserved[2];
} DCP_TABLE_HEADER;

typedef struct DCP_TABLE_AREA {
  uint64_t Base;
  uint64_t Size;
} DCP_TABLE_AREA;

typedef struct DCP_TABLE_SEGMENT {
  uint64_t Address;
  uint64_t Physical;
  uint64_t Size;
  uint64_t Text; /* 1 = code, read-only */
} DCP_TABLE_SEGMENT;

typedef struct DCP_TABLE_PIPE {
  uint32_t Pipe; /* number for the port driver and for the reset method */
  uint32_t LineCount;
  uint32_t SegmentCount;
  uint32_t RegisterCount;
  char Name[DCP_TABLE_NAME]; /* chip and pipe, zero filled */
  uint64_t AddressBase;
  uint64_t TableStart, TableEnd; /* tables of the coprocessor's DART */
  uint64_t FirmwareFirst, FirmwareEnd;
  uint64_t FrameFirst, FrameEnd;
  DCP_TABLE_AREA Block[DcpBlockCount];
  DCP_TABLE_SEGMENT Segments[DCP_BACKEND_MAX_SEGMENTS];
  DCP_TABLE_AREA Registers[DCP_BACKEND_MAX_REGISTERS];
} DCP_TABLE_PIPE;

/* Memory of Windows below 4 GiB and what stands behind it.  Above, guest and
 * physical address are the same. */
typedef struct DCP_TABLE_RANGE {
  uint64_t Guest;
  uint64_t Physical;
  uint64_t Size;
} DCP_TABLE_RANGE;

_Static_assert(sizeof(DCP_TABLE_HEADER) == 64, "table layout");
_Static_assert(sizeof(DCP_TABLE_PIPE) == 528, "table layout");
_Static_assert(sizeof(DCP_TABLE_RANGE) == 24, "table layout");

typedef struct DCP_TABLE {
  const DCP_TABLE_HEADER *Header;
  const DCP_TABLE_PIPE *Pipes;
  const DCP_TABLE_RANGE *Ranges;
} DCP_TABLE;

typedef enum DCP_TABLE_STATUS {
  DcpTableOk = 0,
  DcpTableShape,   /* length, checksum, version, sizes, order */
  DcpTableUnknown, /* a name this driver has no row for */
  DcpTableArea,    /* block missing, too small, not aligned or overlapping */
  DcpTableFirmware,
  DcpTableMemory,
} DCP_TABLE_STATUS;

/* data: 8-byte aligned; must stay while *table is used. */
DCP_TABLE_STATUS DcpTableOpen(DCP_TABLE *table, const void *data, size_t size);

/* Whether start is inside a block or a register range of a pipe: its index,
 * else PipeCount.  *block: DCP_BLOCK_KIND, or DcpBlockCount for the others. */
uint32_t DcpTableFind(const DCP_TABLE *table, uint64_t start,
                      uint32_t *block);

/* All but Io, Os and OsContext. */
void DcpTableConfig(const DCP_TABLE_PIPE *pipe, DCP_BACKEND_CONFIG *config);

/* The piece from guest on that is contiguous for a device, 0 = unknown. */
uint64_t DcpTableTranslate(const DCP_TABLE *table, uint64_t guest,
                           uint64_t size, uint64_t *physical);

#endif
