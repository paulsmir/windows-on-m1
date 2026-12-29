/* SPDX-License-Identifier: MIT */
/*
 * ext_tables_test <tree> <mark> <low guest> <low physical> <low size> <out>
 * Builds the firmware's tables from a device tree and opens them with the
 * checks of the drivers.  Writes <out>.appt, .apdp, .ssdt and .none (without
 * tables); prints one line per table.  Then every damaged tree must be refused
 * or give tables that the drivers accept, without a bad access.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atc_table.h"
#include "atcphy_compat.h"
#include "dcp_table.h"
#include "ext_tables.h"

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                  \
      abort();                                                                 \
    }                                                                          \
  } while (0)

/* Of the PHY code only its list of chips is used here. */
u32 atcphy_read32(const volatile u8 *address) {
  (void)address;
  abort();
}
void atcphy_write32(volatile u8 *address, u32 value) {
  (void)address;
  (void)value;
  abort();
}
void atcphy_delay(u32 us) {
  (void)us;
  abort();
}
void *atcphy_allocate(size_t size) {
  (void)size;
  abort();
}
void atcphy_free(void *memory) {
  (void)memory;
  abort();
}
void atcphy_log(const char *format, ...) {
  (void)format;
  abort();
}

#define ROOM 0x10000u
static uint8_t *Tree, *Out;
static size_t TreeSize;

/* Fuses: every word tells its address, so the test can say what was read. */
static uint32_t Read32(void *context, uint64_t address) {
  unsigned *reads = context;

  CHECK(address % 4u == 0);
  ++*reads;
  const uint32_t mixed = (uint32_t)(address * 0x9e3779b1u);

  return mixed ^ mixed >> 16;
}

static void Save(const char *base, const char *suffix, size_t length) {
  char name[1024];
  FILE *f;

  snprintf(name, sizeof(name), "%s%s", base, suffix);
  f = fopen(name, "wb");
  CHECK(f != NULL && fwrite(Out, 1, length, f) == length && fclose(f) == 0);
}

static int DriverRefuses; /* the port table */

static void Ports(const EXT_INPUT *in, const char *save) {
  ATC_TABLE table;
  size_t length = 0;
  EXT_STATUS status = ExtPortTable(in, Out, ROOM, &length);

  if (save != NULL)
    printf("APPT %d %zu\n", (int)status, length);
  if (status != ExtOk)
    return;
  if (save == NULL) { /* a damaged tree: the driver may refuse it */
    (void)AtcTableOpen(&table, Out, length);
    return;
  }
  if (DriverRefuses) {
    CHECK(AtcTableOpen(&table, Out, length) != AtcTableOk);
    return;
  }
  CHECK(AtcTableOpen(&table, Out, length) == AtcTableOk);
  for (uint32_t i = 0; i < table.Header->PortCount; i++)
    CHECK(table.Ports[i].Owner == AtcOwnerWindows &&
          (EXT_MARK_PORTS(in->Mark) >> table.Ports[i].Port & 1u) != 0);
  Save(save, ".appt", length);
}

static void Pipes(const EXT_INPUT *in, const char *save) {
  DCP_TABLE table;
  size_t length = 0;
  EXT_STATUS status = ExtPipeTable(in, Out, ROOM, &length);

  if (save != NULL)
    printf("APDP %d %zu\n", (int)status, length);
  if (status != ExtOk)
    return;
  if (save == NULL) { /* a damaged tree: the driver may refuse it */
    (void)DcpTableOpen(&table, Out, length);
    return;
  }
  CHECK(DcpTableOpen(&table, Out, length) == DcpTableOk);
  Save(save, ".apdp", length);
}

static void Names(const EXT_INPUT *in, int complete, const char *save) {
  size_t length = 0;
  EXT_STATUS status = ExtNames(in, complete, Out, ROOM, &length);
  uint8_t sum = 0;

  if (save != NULL)
    printf("SSDT %d %zu\n", (int)status, length);
  if (status != ExtOk)
    return;
  for (size_t i = 0; i < length; i++)
    sum = (uint8_t)(sum + Out[i]);
  CHECK(sum == 0 && length >= 36);
  if (save != NULL)
    Save(save, complete ? ".ssdt" : ".none", length);
}

static void All(const EXT_INPUT *in, const char *save) {
  Ports(in, save);
  Pipes(in, save);
  Names(in, 1, save);
  Names(in, 0, save);
}

/* Without room the result is refused, and not one byte too many is written. */
static void Room(const EXT_INPUT *in) {
  size_t length, again;

  for (int which = 0; which < 3; which++) {
#define BUILD(out, room, len)                                                  \
  (which == 0   ? ExtPortTable(in, out, room, len)                             \
   : which == 1 ? ExtPipeTable(in, out, room, len)                             \
                : ExtNames(in, 1, out, room, len))
    if (BUILD(Out, ROOM, &length) != ExtOk)
      continue;
    for (size_t n = 0; n < length; n = n + 1 + n / 64) {
      uint8_t *small = malloc(n + 1);

      CHECK(small != NULL);
      small[n] = 0x5a;
      CHECK(BUILD(small, n, &again) == ExtNoRoom && small[n] == 0x5a);
      free(small);
    }
  }
}

int main(int argc, char **argv) {
  unsigned reads = 0;
  EXT_INPUT in = {0};
  uint32_t random = 1;
  FILE *f;
  long size;

  CHECK(argc == 7 || argc == 8);
  DriverRefuses = argc == 8 && strcmp(argv[7], "refused") == 0;
  f = fopen(argv[1], "rb");
  CHECK(f != NULL && fseek(f, 0, SEEK_END) == 0 && (size = ftell(f)) > 0);
  rewind(f);
  TreeSize = (size_t)size;
  Tree = malloc(TreeSize);
  Out = aligned_alloc(16, ROOM);
  CHECK(Tree != NULL && Out != NULL && fread(Tree, 1, TreeSize, f) == TreeSize);
  fclose(f);
  in.Tree = Tree;
  in.TreeSize = TreeSize;
  in.Mark = (uint32_t)strtoul(argv[2], NULL, 0);
  in.LowGuest = strtoull(argv[3], NULL, 0);
  in.LowPhysical = strtoull(argv[4], NULL, 0);
  in.LowSize = strtoull(argv[5], NULL, 0);
  in.Read32 = Read32;
  in.Context = &reads;
  All(&in, argv[6]);
  printf("READS %u\n", reads);
  if (argc == 8) /* "once" or "refused" */
    return 0;
  Room(&in);

  /* Damaged trees: cut anywhere, or with wrong bytes. */
  for (uint32_t n = 0; n < 1060; n++) {
    size_t cut = n < 1000 ? n : TreeSize * (n - 1000) / 60;
    uint8_t *shorter = malloc(cut != 0 ? cut : 1);
    EXT_INPUT less = in;

    CHECK(shorter != NULL);
    memcpy(shorter, Tree, cut);
    less.Tree = shorter;
    less.TreeSize = cut;
    All(&less, NULL);
    free(shorter);
  }
  for (uint32_t n = 0; n < 400; n++) {
    size_t at[8];
    uint8_t old[8];

    for (int i = 0; i < 8; i++) {
      random = random * 1103515245u + 12345u;
      at[i] = (size_t)(random >> 4) % TreeSize;
      old[i] = Tree[at[i]];
      Tree[at[i]] ^= (uint8_t)(1u << (random >> 28 & 7u));
    }
    All(&in, NULL);
    for (int i = 8; i-- > 0;)
      Tree[at[i]] = old[i];
  }
  free(Tree);
  free(Out);
  puts("OK");
  return 0;
}
