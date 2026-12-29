/* SPDX-License-Identifier: MIT */
/* <tree> <mark> <bits: which calls of Install fail>.  Prints every call. */
#include <stdio.h>
#include <stdlib.h>

#include "ext_publish.h"

static unsigned Calls, Fail;

static uint32_t Read32(void *context, uint64_t address) {
  (void)context;
  return (uint32_t)address;
}

static int Install(void *context, const uint8_t *table, size_t length,
                   size_t *key) {
  uint8_t sum = 0;

  if (context != &Calls || length < 36)
    abort();
  for (size_t i = 0; i < length; i++)
    sum = (uint8_t)(sum + table[i]);
  if (sum != 0)
    abort();
  /* The names with and without content differ in length only. */
  printf("install %.4s%s", (const char *)table, length < 64 ? " owner" : "");
  if ((Fail >> Calls++ & 1u) != 0) {
    puts(" refused");
    return 1;
  }
  printf(" %u\n", Calls);
  *key = Calls;
  return 0;
}

static int Remove(void *context, size_t key) {
  if (context != &Calls)
    abort();
  printf("remove %zu\n", key);
  return 0;
}

int main(int argc, char **argv) {
  const EXT_ACPI acpi = {Install, Remove, &Calls};
  EXT_STATUS why = ExtNoRoom;
  EXT_PUBLISHED result;
  EXT_INPUT in = {0};
  uint8_t *room, *tree;
  FILE *f;
  long size;

  if (argc != 4 || (f = fopen(argv[1], "rb")) == NULL ||
      fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) <= 0)
    return 2;
  rewind(f);
  tree = malloc((size_t)size);
  room = aligned_alloc(16, EXT_TABLE_ROOM);
  if (tree == NULL || room == NULL ||
      fread(tree, 1, (size_t)size, f) != (size_t)size)
    return 2;
  fclose(f);
  in.Tree = tree;
  in.TreeSize = (size_t)size;
  in.Mark = (uint32_t)strtoul(argv[2], NULL, 0);
  in.LowGuest = 0x100000;
  in.LowPhysical = 0x8a0100000ull;
  in.LowSize = 0x3ff00000;
  in.Read32 = Read32;
  Fail = (unsigned)strtoul(argv[3], NULL, 0);
  result = ExtPublish(&in, &acpi, room, &why);
  printf("result %d %d\n", (int)result, (int)why);
  free(tree);
  free(room);
  return 0;
}
