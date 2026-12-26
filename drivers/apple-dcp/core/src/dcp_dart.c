/* SPDX-License-Identifier: MIT */
#include "dcp_dart.h"

#include <string.h>

#define VALID 1ull
#define PAGE_SHIFT 14u
#define TABLE_SHIFT 25u
#define ROOT_SHIFT 36u
#define INDEX_MASK (DCP_DART_ENTRIES - 1u)

const DCP_DART_FORMAT DcpDartT8020 = {
    .AddressMask = 0x000000ffffffc000ull,
    .AddressShift = 14,
    /* Valid, no sub-page protection: the sub-page range covers the page. */
    .LeafBits = 0x000fff0000000003ull,
    /* m1n1 sets this bit when it maps the firmware's text; nobody states what
     * it means, so nothing else gets it. */
    .TextBits = 4,
    /* Known for this table format (first of two) from Linux io-pgtable-dart;
     * not yet tried on this DART (E7 reads it back). */
    .NoWriteBits = 0x80,
    .Roots = 4,
};

void DcpDartInit(DCP_DART *dart, const DCP_DART_FORMAT *format,
                 const DCP_DART_OPS *ops, void *context, uint64_t first,
                 uint64_t end) {
  memset(dart, 0, sizeof(*dart));
  dart->Format = format;
  dart->Ops = ops;
  dart->Context = context;
  dart->First = first;
  dart->End = end;
}

static uint64_t PhysicalOf(const DCP_DART *dart, uint64_t entry) {
  return ((entry & dart->Format->AddressMask) >> dart->Format->AddressShift)
         << PAGE_SHIFT;
}

static uint64_t EntryFor(const DCP_DART *dart, uint64_t physical) {
  return ((physical >> PAGE_SHIFT) << dart->Format->AddressShift) &
         dart->Format->AddressMask;
}

/* Page aligned and representable. */
static bool PhysicalOk(const DCP_DART *dart, uint64_t physical) {
  return (physical & (DCP_DART_PAGE - 1u)) == 0 &&
         PhysicalOf(dart, EntryFor(dart, physical)) == physical;
}

static bool RangeOk(const DCP_DART *dart, uint64_t address, uint64_t size) {
  uint64_t limit = (uint64_t)dart->Format->Roots << ROOT_SHIFT;

  return size != 0 && ((address | size) & (DCP_DART_PAGE - 1u)) == 0 &&
         address < limit && size <= limit - address;
}

/* The table that entry points to, or NULL if it must not be read. */
static uint64_t *TableOf(const DCP_DART *dart, uint64_t entry) {
  uint64_t physical = PhysicalOf(dart, entry);
  uint32_t i;

  for (i = 0; i < dart->TableCount; i++)
    if (dart->Tables[i].Physical == physical)
      return dart->Tables[i].Table;
  if (physical >= dart->RegionStart && physical < dart->RegionEnd &&
      dart->RegionEnd - physical >= DCP_DART_PAGE)
    return dart->Ops->FirmwareTable(dart->Context, physical);
  return NULL;
}

static uint64_t *RootEntry(const DCP_DART *dart, uint64_t address) {
  uint64_t *root = dart->Root[(address >> ROOT_SHIFT) &
                              (DCP_DART_MAX_ROOTS - 1u)];

  return root ? &root[(address >> TABLE_SHIFT) & INDEX_MASK] : NULL;
}

/* The leaf entry of address, or NULL if no readable table exists there. */
static uint64_t *Leaf(const DCP_DART *dart, uint64_t address) {
  uint64_t *entry = RootEntry(dart, address);
  uint64_t *table;

  if (entry == NULL || !(*entry & VALID))
    return NULL;
  table = TableOf(dart, *entry);
  return table ? &table[(address >> PAGE_SHIFT) & INDEX_MASK] : NULL;
}

static bool Invalidate(DCP_DART *dart) {
  DCP_BARRIER();
  if (dart->Ops->Invalidate(dart->Context))
    return true;
  dart->Stale = true;
  return false;
}

bool DcpDartTranslate(const DCP_DART *dart, uint64_t address,
                      uint64_t *physical) {
  const uint64_t *leaf;

  if (address >> ROOT_SHIFT >= dart->Format->Roots)
    return false;
  leaf = Leaf(dart, address);
  if (leaf == NULL || !(*leaf & VALID))
    return false;
  *physical = PhysicalOf(dart, *leaf) | (address & (DCP_DART_PAGE - 1u));
  return true;
}

DCP_STATUS DcpDartFind(const DCP_DART *dart, uint64_t size, uint64_t alignment,
                       uint64_t *address) {
  uint64_t start, at, need;

  if (size == 0 || (size & (DCP_DART_PAGE - 1u)) ||
      alignment < DCP_DART_PAGE || (alignment & (alignment - 1u)) ||
      size > dart->End - dart->First)
    return DcpInvalid;
  need = size + DCP_DART_PAGE;
  start = (dart->First + alignment - 1u) & ~(alignment - 1u);
  while (start < dart->End && need <= dart->End - start) {
    /* The page before it must be free too: it guards the mapping there. */
    for (at = start > dart->First ? start - DCP_DART_PAGE : start;
         at < start + need;) {
      const uint64_t *entry = RootEntry(dart, at);
      const uint64_t *leaf;

      if (entry == NULL)
        return DcpFull;
      if (!(*entry & VALID)) { /* the whole table range is free */
        at = (at | (DCP_DART_SPAN - 1u)) + 1u;
        continue;
      }
      leaf = Leaf(dart, at);
      if (leaf == NULL || (*leaf & VALID))
        break;
      at += DCP_DART_PAGE;
    }
    if (at >= start + need) {
      *address = start;
      return DcpOk;
    }
    start = (at + 2u * DCP_DART_PAGE + alignment - 1u) & ~(alignment - 1u);
  }
  return DcpFull;
}

static DCP_STATUS EnsureTable(DCP_DART *dart, uint64_t address) {
  uint64_t *entry = RootEntry(dart, address);
  DCP_DART_TABLE *table;

  if (entry == NULL)
    return DcpInvalid;
  if (*entry & VALID)
    return TableOf(dart, *entry) ? DcpOk : DcpInvalid;
  if (dart->TableCount == DCP_DART_MAX_TABLES)
    return DcpFull;
  table = &dart->Tables[dart->TableCount];
  if (!dart->Ops->AllocateTable(dart->Context, &table->Table, &table->Physical))
    return DcpFull;
  if (!PhysicalOk(dart, table->Physical)) {
    dart->Ops->FreeTable(dart->Context, table->Table, table->Physical);
    return DcpInvalid;
  }
  table->Root = (uint32_t)(address >> ROOT_SHIFT);
  table->Index = (uint32_t)(address >> TABLE_SHIFT) & INDEX_MASK;
  dart->TableCount++;
  DCP_BARRIER(); /* the zeroed table is visible before the pointer to it */
  *entry = EntryFor(dart, table->Physical) | VALID;
  return DcpOk;
}

/* pages == NULL: one contiguous block that starts at physical. */
static uint64_t PageAt(const uint64_t *pages, uint64_t physical, uint64_t at) {
  return pages != NULL ? pages[at / DCP_DART_PAGE] : physical + at;
}

static DCP_STATUS MapAll(DCP_DART *dart, uint64_t address,
                         const uint64_t *pages, uint64_t physical,
                         uint64_t size, uint64_t extra) {
  uint64_t bits = dart->Format->LeafBits | extra;
  uint64_t at;
  DCP_STATUS status;

  /* Look first, write later: a refused request leaves no trace. */
  for (at = 0; at < size; at += DCP_DART_PAGE) {
    const uint64_t *leaf;

    if (!PhysicalOk(dart, PageAt(pages, physical, at)))
      return DcpInvalid;
    if (at == 0 || ((address + at) & (DCP_DART_SPAN - 1u)) == 0) {
      status = EnsureTable(dart, address + at);
      if (status != DcpOk)
        return status;
    }
    leaf = Leaf(dart, address + at);
    if (leaf == NULL || (*leaf & VALID))
      return DcpBusy;
  }
  for (at = 0; at < size; at += DCP_DART_PAGE)
    *Leaf(dart, address + at) =
        EntryFor(dart, PageAt(pages, physical, at)) | bits;
  if (Invalidate(dart))
    return DcpOk;
  for (at = 0; at < size; at += DCP_DART_PAGE)
    *Leaf(dart, address + at) = 0;
  return DcpInvalid;
}

static uint64_t Text(const DCP_DART *dart, bool text) {
  return text ? dart->Format->TextBits : 0;
}

DCP_STATUS DcpDartMap(DCP_DART *dart, uint64_t address, uint64_t physical,
                      uint64_t size, bool text) {
  if (!RangeOk(dart, address, size) || physical > ~(uint64_t)0 - size)
    return DcpInvalid;
  return MapAll(dart, address, NULL, physical, size, Text(dart, text));
}

DCP_STATUS DcpDartMapPages(DCP_DART *dart, uint64_t address,
                           const uint64_t *pages, uint32_t count,
                           bool text) {
  uint64_t size = (uint64_t)count * DCP_DART_PAGE;

  if (pages == NULL || !RangeOk(dart, address, size))
    return DcpInvalid;
  return MapAll(dart, address, pages, 0, size, Text(dart, text));
}

DCP_STATUS DcpDartMapReadOnly(DCP_DART *dart, uint64_t address,
                              uint64_t physical, uint64_t size) {
  if (dart->Format->NoWriteBits == 0)
    return DcpUnsupported;
  if (!RangeOk(dart, address, size) || physical > ~(uint64_t)0 - size)
    return DcpInvalid;
  return MapAll(dart, address, NULL, physical, size, dart->Format->NoWriteBits);
}

DCP_STATUS DcpDartPoint(DCP_DART *dart, uint64_t address, uint64_t physical,
                        uint64_t size, bool repeat) {
  const uint64_t bits = dart->Format->LeafBits | dart->Format->NoWriteBits;
  uint64_t *leaf = NULL;
  uint64_t at;

  if (dart->Format->NoWriteBits == 0 || !RangeOk(dart, address, size) ||
      physical > ~(uint64_t)0 - size || !PhysicalOk(dart, physical) ||
      !PhysicalOk(dart, repeat ? physical : physical + size - DCP_DART_PAGE))
    return DcpInvalid;
  for (at = 0; at < size; at += DCP_DART_PAGE)
    if (at == 0 || ((address + at) & (DCP_DART_SPAN - 1u)) == 0)
      if (Leaf(dart, address + at) == NULL)
        return DcpInvalid; /* not mapped by us: nothing was written */
  for (at = 0; at < size; at += DCP_DART_PAGE, leaf++) {
    if (at == 0 || ((address + at) & (DCP_DART_SPAN - 1u)) == 0)
      leaf = Leaf(dart, address + at);
    *leaf = EntryFor(dart, repeat ? physical : physical + at) | bits;
  }
  return Invalidate(dart) ? DcpOk : DcpInvalid;
}

bool DcpDartIsReadOnly(const DCP_DART *dart, uint64_t address, uint64_t size) {
  const uint64_t bits = dart->Format->NoWriteBits;
  uint64_t at;

  if (bits == 0 || !RangeOk(dart, address, size))
    return false;
  for (at = 0; at < size; at += DCP_DART_PAGE) {
    const uint64_t *leaf = Leaf(dart, address + at);

    if (leaf == NULL || !(*leaf & VALID) || (*leaf & bits) != bits)
      return false;
  }
  return true;
}

DCP_STATUS DcpDartUnmap(DCP_DART *dart, uint64_t address, uint64_t size) {
  uint64_t at;

  if (!RangeOk(dart, address, size))
    return DcpInvalid;
  for (at = 0; at < size; at += DCP_DART_PAGE) {
    uint64_t *leaf = Leaf(dart, address + at);

    if (leaf)
      *leaf = 0;
  }
  return Invalidate(dart) ? DcpOk : DcpInvalid;
}

static bool Kept(const DCP_DART_RANGE *keep, uint32_t count, uint64_t address,
                 uint64_t physical) {
  uint32_t i;

  for (i = 0; i < count; i++)
    if (address >= keep[i].Address &&
        address - keep[i].Address < keep[i].Size &&
        physical == keep[i].Physical + (address - keep[i].Address))
      return true;
  return false;
}

DCP_STATUS DcpDartClean(DCP_DART *dart, const DCP_DART_RANGE *keep,
                        uint32_t count, uint32_t *removed) {
  uint32_t root, i, j;

  *removed = 0;
  for (root = 0; root < dart->Format->Roots; root++) {
    uint64_t *top = dart->Root[root];

    for (i = 0; top != NULL && i < DCP_DART_ENTRIES; i++) {
      uint64_t *table;

      if (!(top[i] & VALID))
        continue;
      table = TableOf(dart, top[i]);
      if (table == NULL) {
        top[i] = 0;
        ++*removed;
        continue;
      }
      for (j = 0; j < DCP_DART_ENTRIES; j++) {
        uint64_t address = ((uint64_t)root << ROOT_SHIFT) |
                           ((uint64_t)i << TABLE_SHIFT) |
                           ((uint64_t)j << PAGE_SHIFT);

        if ((table[j] & VALID) &&
            !Kept(keep, count, address, PhysicalOf(dart, table[j]))) {
          table[j] = 0;
          ++*removed;
        }
      }
    }
  }
  if (!Invalidate(dart))
    return DcpInvalid;
  dart->Stale = false; /* the device is stopped and the TLB is empty */
  return DcpOk;
}

DCP_STATUS DcpDartEnsure(DCP_DART *dart, const DCP_DART_RANGE *keep,
                         uint32_t count, uint32_t *added) {
  uint32_t i;

  *added = 0;
  for (i = 0; i < count; i++) {
    uint64_t at, found;

    if (!RangeOk(dart, keep[i].Address, keep[i].Size))
      return DcpInvalid;
    for (at = 0; at < keep[i].Size; at += DCP_DART_PAGE) {
      DCP_STATUS status;

      if (DcpDartTranslate(dart, keep[i].Address + at, &found)) {
        if (found != keep[i].Physical + at)
          return DcpInvalid;
        continue;
      }
      status = DcpDartMap(dart, keep[i].Address + at, keep[i].Physical + at,
                          DCP_DART_PAGE, keep[i].Text);
      if (status != DcpOk)
        return status;
      ++*added;
    }
  }
  return DcpOk;
}

DCP_STATUS DcpDartRelease(DCP_DART *dart) {
  uint32_t i;

  for (i = 0; i < dart->TableCount; i++) {
    const DCP_DART_TABLE *table = &dart->Tables[i];

    dart->Root[table->Root][table->Index] = 0;
  }
  if (!Invalidate(dart) || dart->Stale)
    return DcpInvalid; /* the tables stay allocated */
  for (i = 0; i < dart->TableCount; i++)
    dart->Ops->FreeTable(dart->Context, dart->Tables[i].Table,
                         dart->Tables[i].Physical);
  dart->TableCount = 0;
  return DcpOk;
}
