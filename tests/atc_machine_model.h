/* SPDX-License-Identifier: MIT */
/*
 * The machine around one USB-C port for tests: its table, its registers with a
 * few rules of the hardware that abort when they are broken, and what a DART
 * translates.
 */
#ifndef ATC_MACHINE_MODEL_H
#define ATC_MACHINE_MODEL_H

#include "atc_hw_model.h"
#include "atc_table.h"
#include "dcp_hw.h"

#define MS 1000ull
static const char *Where = "";
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s [%s]\n", __FILE__, __LINE__, #x, Where);      \
      abort();                                                                 \
    }                                                                          \
  } while (0)

/* ---- a machine table ------------------------------------------------------- */

typedef struct BLOB {
  ATC_TABLE_HEADER H;
  ATC_TABLE_PORT P[2];
  ATC_TABLE_RANGE R[2];
  struct atcphy_tunable_entry T[4];
  uint8_t After[8];
} BLOB;

static void Sum(BLOB *t) {
  const uint8_t *p = (const uint8_t *)t;
  uint8_t sum = 0;

  t->H.Checksum = 0;
  for (size_t i = 0; i < t->H.Length && i < sizeof(*t); i++)
    sum = (uint8_t)(sum + p[i]);
  t->H.Checksum = (uint8_t)(0u - sum);
}

static void MakePort(ATC_TABLE_PORT *p, uint32_t n) {
  uint64_t base = 0x500000000ull + ((uint64_t)n << 32);
  static const uint32_t size[AtcTableBlockCount] = {
      0x4000, 0x11800, 0x4000, 0x100000, 0x4000, 0x4c000,
      0x4000, 0x4000,  0x8000, 0x4000,   0x4000};

  memset(p, 0, sizeof(*p));
  p->Port = n;
  p->Owner = AtcOwnerWindows;
  p->Address = n ? 0x3f : 0x38;
  p->Pin = 106;
  p->PinCount = 212;
  p->PinGroup = 0;
  p->DartStream[1] = 1;
  p->PipeInput[0] = 1;
  p->PipeInput[1] = p->PipeInput[2] = p->PipeInput[3] = ATC_TABLE_NO_INPUT;
  strcpy(p->Controller, "usbc,cd3217");
  strcpy(p->Bus, "i2c,t8101");
  strcpy(p->Pins, "gpio,t8101");
  strcpy(p->Phy, "atc-phy,t8103");
  strcpy(p->Usb, "usb-drd,t8103");
  strcpy(p->Crossbar, "atc-dpxbar,t8103");
  strcpy(p->Dart, "dart,t8020");
  for (uint32_t i = 0; i < AtcTableBlockCount; i++) {
    p->Block[i].Base = base + i * 0x1000000ull;
    p->Block[i].Size = size[i];
  }
  p->Block[AtcTableI2c].Base = 0x235010000ull;
  p->Block[AtcTablePins].Base = 0x23c100000ull;
  p->Tunables[AtcTunableAxi] = (ATC_TABLE_SLICE){0, 1};
  p->Tunables[AtcTunableCommonA] = (ATC_TABLE_SLICE){1, 2};
  p->Tunables[AtcTunableDpLane1] = (ATC_TABLE_SLICE){3, 1};
}

static void MakeTable(BLOB *t) {
  memset(t, 0, sizeof(*t));
  t->H.Signature = ATC_TABLE_SIGNATURE;
  t->H.Length = (uint32_t)offsetof(BLOB, After);
  t->H.Version = ATC_TABLE_VERSION;
  t->H.HeaderSize = sizeof(t->H);
  t->H.PortCount = 2;
  t->H.PortSize = sizeof(ATC_TABLE_PORT);
  t->H.RangeCount = 2;
  t->H.RangeSize = sizeof(ATC_TABLE_RANGE);
  t->H.TunableCount = 4;
  t->H.TunableSize = sizeof(struct atcphy_tunable_entry);
  MakePort(&t->P[0], 0);
  MakePort(&t->P[1], 1);
  t->R[0] = (ATC_TABLE_RANGE){0x0, 0x8a0000000ull, 0x10000000};
  t->R[1] = (ATC_TABLE_RANGE){0x10000000, 0x8c0000000ull, 0x30000000};
  t->T[0] = (struct atcphy_tunable_entry){0x10, 0xff, 0x12};
  t->T[1] = (struct atcphy_tunable_entry){0x2a38, 0x7f, 0x34};
  t->T[2] = (struct atcphy_tunable_entry){0x45000, 0xffffffff, 0x56};
  t->T[3] = (struct atcphy_tunable_entry){0x13010, 0xf0, 0x70};
  Sum(t);
}

/* ---- registers -------------------------------------------------------------- */

#define PHY(n) (((uint64_t)(n) + 1u) << 28)
enum { P_CORE, P_AXI, P_USB2, P_PIPE, P_DP, P_COUNT };
static uint32_t Phy[P_COUNT][0x4c000 / 4];
static uint32_t Dart[2][0x400 / 4];
static bool Power, DartLocked, ApbStuck, RateChange;

static bool Released(void) { return (M.Reg[M_PIPE][7] & 1u) != 0; }
static bool Running(void) { return (M.Reg[M_USB][8] & 1u) != 0; }
static bool PipeOnUsb3(void) { return (M.Reg[M_PIPE][3] >> 3 & 7u) == 1u; }
static bool PhyPowered(void) { return (Phy[P_CORE][0x20000 / 4] & 2u) != 0; }

static uint32_t BlockRead(void *c, ATC_BLOCK block, uint32_t offset) {
  (void)c;
  CHECK(Power);
  CHECK(block != AtcBlockUsb || Released());
  return ModelRead((uint32_t)block, offset);
}
static void BlockWrite(void *c, ATC_BLOCK block, uint32_t offset, uint32_t v) {
  (void)c;
  CHECK(Power);
  CHECK(block != AtcBlockUsb || Released());
  /* Pins of other drivers. */
  CHECK(block != AtcBlockPins || offset == 4u * 106u || offset == 0x80cu);
  ModelWrite((uint32_t)block, offset, v);
}
static void Delay(void *c, uint32_t us) {
  (void)c;
  M.Clock += us;
}

static uint32_t *PhyCell(uint64_t address, uint32_t *block) {
  uint32_t offset = (uint32_t)(address & 0xfffffffu);

  *block = (uint32_t)(address >> 28) - 1u;
  CHECK(Power && *block < P_COUNT && offset < sizeof(Phy[0]) &&
        offset % 4 == 0);
  /* Inside what the table promised. */
  CHECK(offset < (*block == P_CORE ? 0x4c000u : *block == P_DP ? 0x8000u
                                                                : 0x4000u));
  return *block == P_PIPE ? &M.Reg[M_PIPE][offset / 4] : &Phy[*block][offset / 4];
}
static uint32_t PhyRead(uint64_t address) {
  uint32_t block, v = *PhyCell(address, &block);

  if (address == PHY(P_PIPE) + 0x14)
    return M.Reg[M_PIPE][4] & 1u;
  if (address == PHY(P_CORE) + 0x20004)
    return ApbStuck ? 0 : Phy[P_CORE][0x20000 / 4];
  if (address == PHY(P_CORE) + 0x0a74 || address == PHY(P_CORE) + 0x804)
    return v | 1u;
  if (address == PHY(P_CORE) + 0x7044)
    return v | 1u << 3;
  if (address == PHY(P_CORE) + 0x9c)
    return (v | 1u) & ~(1u << 23);
  if (address == PHY(P_CORE) + 0x2000)
    return (v & ~2u) | (v & 1u) << 1;
  return v;
}
static void PhyWrite(uint64_t address, uint32_t v) {
  uint32_t block, *cell = PhyCell(address, &block);

  /* Under a running controller only the DisplayPort clocks change: no reset,
   * no power, no lane assignment, nothing of the PIPE or of USB 2. */
  if (Running())
    CHECK(RateChange && (block == P_DP || block == P_CORE) &&
          address != PHY(P_CORE) + 0x20000 && address != PHY(P_CORE) + 0x48 &&
          address != PHY(P_CORE) + 0x4c && address != PHY(P_CORE) + 0x20008);
  if (address == PHY(P_PIPE) + 0x1c && (*cell & 1u) && !(v & 1u)) {
    /* Into reset: the PIPE has left the USB 3 PHY, the core was told. */
    CHECK(!PipeOnUsb3());
    CHECK(M.Reg[M_USB][0xc2c0 / 4] & 1u << 17);
  }
  /* Host or device: only while the controller is in reset. */
  if (address == PHY(P_USB2) + 0x8 && ((*cell ^ v) & 7u << 12))
    CHECK(!Released());
  if (address == PHY(P_CORE) + 0x20000 && (*cell & 2u) && !(v & 2u))
    CHECK(!PipeOnUsb3()); /* its clock comes from the PHY */
  *cell = v;
}
static uint32_t DartRegRead(void *c, DCP_BLOCK_KIND block, uint32_t offset) {
  uint32_t *reg = c;

  (void)block;
  CHECK(Power && offset < 0x400);
  if (offset == 0x20)
    return 0;
  if (offset == 0x60)
    return DartLocked ? 1u << 15 : 0;
  return reg[offset / 4];
}
static void DartRegWrite(void *c, DCP_BLOCK_KIND block, uint32_t offset,
                      uint32_t v) {
  uint32_t *reg = c;

  (void)block;
  CHECK(Power && offset < 0x400);
  CHECK(!Running() || offset < 0x100 || v == 0); /* only to close it */
  reg[offset / 4] = v;
}

static uint64_t *TableAt(uint64_t physical); /* the test's own memory */
/* What the device reaches at this address, 0 = nothing. */
static uint64_t Walk(uint32_t dart, uint32_t stream, uint64_t address) {
  uint32_t ttbr = Dart[dart][(0x200 + 16 * stream) / 4];
  uint64_t entry;
  uint64_t *table;

  if (Dart[dart][(0x100 + 4 * stream) / 4] != 1u << 7 || !(ttbr >> 31))
    return 0;
  table = TableAt((uint64_t)(ttbr & 0x7fffffff) << 12);
  entry = table[address >> 25];
  if (!(entry & 1))
    return 0;
  table = TableAt(entry & 0xffffffc000ull);
  entry = table[address >> 14 & 2047];
  return entry & 1 ? (entry & 0xffffffc000ull) | (address & 0x3fff) : 0;
}

/* As the firmware leaves it: USB 3 up, every DART stream in bypass. */
static void Machine(void) {
  ModelReset(0);
  memset(Phy, 0, sizeof(Phy));
  memset(Dart, 0, sizeof(Dart));
  Power = true;
  DartLocked = ApbStuck = false;
  M.Reg[M_USB][0xc120 / 4] = 0x5533180au;
  M.Reg[M_USB][0] = 0x01000020u;
  M.Reg[M_USB][8] = 1;
  M.Reg[M_PIPE][7] = 1;
  M.Reg[M_PIPE][3] = 1u << 3;
  Phy[P_CORE][0x20000 / 4] = 0x3;
  for (int s = 0; s < 16; s++)
    Dart[0][0x40 + s] = Dart[1][0x40 + s] = 1u << 8;
  M.Size[0x14] = M.Size[0x16] = M.Size[0x18] = 9;
  M.Size[0x1a] = M.Size[0x5f] = 4;
  M.Size[0x20] = 1;
}

/* The port controller reports something new. */
static void Cable(uint32_t status, uint32_t data) {
  uint32_t old = M.Data[0x1a][0];

  for (int i = 0; i < 4; i++) {
    M.Data[0x1a][i] = (uint8_t)(status >> 8 * i);
    M.Data[0x5f][i] = (uint8_t)(data >> 8 * i);
  }
  memset(M.Data[0x14], 0, 9);
  if ((old ^ status) & 1u)
    M.Data[0x14][0] = 2;
  M.Data[0x14][1] = 4;
}

#endif
