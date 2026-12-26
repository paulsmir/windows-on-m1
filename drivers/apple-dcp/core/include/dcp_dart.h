/* SPDX-License-Identifier: MIT */
/*
 * DART page tables (16 KiB pages, two levels), for a DART whose first level
 * was built by the boot firmware or by us.
 *
 * Table format: m1n1 src/dart.c (MIT).  No registers here: the caller installs
 * the roots and supplies the TLB invalidation.
 *
 * Rule: a table is read only if we allocated it or if it lies in the region
 * that the firmware reserved for tables.  Any other table pointer is a
 * left-over of an earlier owner; its memory may belong to anybody now.
 */
#ifndef DCP_DART_H
#define DCP_DART_H

#include "dcp_base.h"

#define DCP_DART_PAGE 0x4000u
#define DCP_DART_ENTRIES 2048u
#define DCP_DART_SPAN ((uint64_t)DCP_DART_PAGE * DCP_DART_ENTRIES) /* 32 MiB */
#define DCP_DART_MAX_ROOTS 4u
#define DCP_DART_MAX_TABLES 128u

/* One DART generation. */
typedef struct DCP_DART_FORMAT {
  uint64_t AddressMask;  /* entry bits that hold the page number */
  uint32_t AddressShift; /* page number << shift */
  uint64_t LeafBits;     /* always set in a mapping */
  uint64_t TextBits;     /* added for the first segment of the firmware */
  uint64_t NoWriteBits;  /* the device may only read; 0 = not offered */
  uint32_t Roots;
} DCP_DART_FORMAT;

extern const DCP_DART_FORMAT DcpDartT8020;

typedef struct DCP_DART_OPS {
  /* CPU view of a table inside the firmware's table region. */
  uint64_t *(*FirmwareTable)(void *context, uint64_t physical);
  /* One zeroed page-aligned page. */
  bool (*AllocateTable)(void *context, uint64_t **table, uint64_t *physical);
  void (*FreeTable)(void *context, uint64_t *table, uint64_t physical);
  /* False if the DART did not confirm in time. */
  bool (*Invalidate)(void *context);
} DCP_DART_OPS;

typedef struct DCP_DART_TABLE {
  uint64_t *Table;
  uint64_t Physical;
  uint32_t Root;
  uint32_t Index;
} DCP_DART_TABLE;

typedef struct DCP_DART {
  const DCP_DART_FORMAT *Format;
  const DCP_DART_OPS *Ops;
  void *Context;
  uint64_t *Root[DCP_DART_MAX_ROOTS]; /* NULL if not installed */
  uint64_t RegionStart;               /* firmware table region, or 0, 0 */
  uint64_t RegionEnd;
  uint64_t First; /* addresses given out by DcpDartFind: First <= a < End */
  uint64_t End;
  uint32_t TableCount;
  DCP_DART_TABLE Tables[DCP_DART_MAX_TABLES]; /* allocated by us */
  bool Stale; /* an invalidation failed: old entries may still be in use */
} DCP_DART;

void DcpDartInit(DCP_DART *dart, const DCP_DART_FORMAT *format,
                 const DCP_DART_OPS *ops, void *context, uint64_t first,
                 uint64_t end);

/* False if address is not mapped. */
bool DcpDartTranslate(const DCP_DART *dart, uint64_t address,
                      uint64_t *physical);

/* Free address range of size bytes; one free page is kept behind it. */
DCP_STATUS DcpDartFind(const DCP_DART *dart, uint64_t size, uint64_t alignment,
                       uint64_t *address);

/* All or nothing.  Never replaces an existing mapping. */
DCP_STATUS DcpDartMap(DCP_DART *dart, uint64_t address, uint64_t physical,
                      uint64_t size, bool text);
/* The same for memory in pieces; pages[] are physical addresses. */
DCP_STATUS DcpDartMapPages(DCP_DART *dart, uint64_t address,
                           const uint64_t *pages, uint32_t count,
                           bool text);
/* The device can read this range but not write it, if this kind of DART has a
 * bit for that: ask DcpDartIsReadOnly. */
DCP_STATUS DcpDartMapReadOnly(DCP_DART *dart, uint64_t address,
                              uint64_t physical, uint64_t size);
/*
 * Points such a range somewhere else while the device may be reading it.
 * repeat: every page of the range becomes the one page at physical.  DcpOk: the
 * device cannot reach the old place any more.  DcpInvalid: not confirmed; the
 * entries are written, so calling it again only repeats the invalidation.
 */
DCP_STATUS DcpDartPoint(DCP_DART *dart, uint64_t address, uint64_t physical,
                        uint64_t size, bool repeat);
/* Every page of the range is mapped and carries the bit, read from the tables. */
bool DcpDartIsReadOnly(const DCP_DART *dart, uint64_t address, uint64_t size);

/*
 * DcpOk only if the DART confirmed the invalidation.  Otherwise the memory
 * must not be freed: the device may still reach it.
 */
DCP_STATUS DcpDartUnmap(DCP_DART *dart, uint64_t address, uint64_t size);

typedef struct DCP_DART_RANGE {
  uint64_t Address;
  uint64_t Physical;
  uint64_t Size;
  bool Text; /* first segment of the firmware image */
} DCP_DART_RANGE;

/*
 * With the device stopped by a reset: removes everything that is not in keep[],
 * including pointers to tables outside the firmware's region.
 */
DCP_STATUS DcpDartClean(DCP_DART *dart, const DCP_DART_RANGE *keep,
                        uint32_t count, uint32_t *removed);
/* Maps what is missing of keep[].  DcpInvalid if a page points elsewhere. */
DCP_STATUS DcpDartEnsure(DCP_DART *dart, const DCP_DART_RANGE *keep,
                         uint32_t count, uint32_t *added);

/* Unlinks our tables, invalidates, then frees them. */
DCP_STATUS DcpDartRelease(DCP_DART *dart);

#endif
