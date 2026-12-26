/* SPDX-License-Identifier: MIT */
/*
 * Table, PHY, USB controller, crossbar, DARTs and port controller joined, then
 * driven by the port core.  Registers are a model that knows a few rules of
 * the hardware and aborts when one is broken.
 */
#include "atc_backend.h"
#include "atc_hw_model.h"
#include "atc_line.h"
#include "atcphy_compat.h"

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

static ATC_TABLE_STATUS Try(BLOB *t) {
  ATC_TABLE table;
  ATC_TABLE_STATUS status;

  Sum(t);
  status = AtcTableOpen(&table, t, sizeof(*t));
  CHECK((status == AtcTableOk) == (table.Header != NULL));
  return status;
}

static void Table(void) {
  static BLOB t;
  ATC_TABLE table;
  struct atcphy_tunables tune;
  uint64_t physical;

  Where = "table";
#define BAD(change, want)                                                      \
  do {                                                                         \
    MakeTable(&t);                                                             \
    change;                                                                    \
    CHECK(Try(&t) == (want));                                                  \
  } while (0)
  BAD((void)0, AtcTableOk);
  BAD(t.H.Signature ^= 1u, AtcTableShape);
  BAD(t.H.Length += 8u, AtcTableShape);
  BAD(t.H.Length -= 12u, AtcTableShape);
  BAD(t.H.Length = 0xffffffffu, AtcTableShape);
  BAD(t.H.Version = 2, AtcTableShape);
  BAD(t.H.PortCount = 0, AtcTableShape);
  BAD(t.H.PortCount = 0xffffffffu, AtcTableShape);
  BAD(t.H.RangeCount = 1, AtcTableShape);
  BAD(t.H.TunableCount = 0xffffffffu, AtcTableShape);
  BAD(t.P[1].Port = 0, AtcTableShape);
  BAD(t.P[1].Owner = 0, AtcTableOwner);
  BAD(t.P[1].Owner = 3, AtcTableOwner);
  BAD(strcpy(t.P[1].Controller, "usbc,sn201202x"), AtcTableUnknown);
  BAD(strcpy(t.P[1].Phy, "atc-phy,t9999"), AtcTableUnknown);
  BAD(strcpy(t.P[1].Crossbar, "atc-dpxbar,t9999"), AtcTableUnknown);
  BAD(strcpy(t.P[1].Dart, "dart,t9999"), AtcTableUnknown);
  BAD(strcpy(t.P[1].Bus, "i2c,t9999"), AtcTableUnknown);
  BAD(strcpy(t.P[1].Pins, "gpio,t9999"), AtcTableUnknown);
  BAD(strcpy(t.P[1].Usb, "usb-drd,t9999"), AtcTableUnknown);
  BAD(memset(t.P[1].Phy, 'a', ATC_TABLE_NAME), AtcTableUnknown);
  BAD(t.P[1].Dart[20] = 'x', AtcTableUnknown);
  BAD(t.P[1].Block[AtcTablePhyCore].Base = 0, AtcTableArea);
  BAD(t.P[1].Block[AtcTablePhyCore].Size = 0x4000, AtcTableArea);
  BAD(t.P[1].Block[AtcTableUsb].Base += 0x10, AtcTableArea);
  BAD(t.P[1].Block[AtcTableDart1] = t.P[1].Block[AtcTableDart0], AtcTableArea);
  BAD(t.P[1].Block[AtcTableUsb] = t.P[0].Block[AtcTableUsb], AtcTableArea);
  BAD(t.P[1].Block[AtcTablePhyDp].Base =
          t.P[1].Block[AtcTablePhyCore].Base + 0x40000,
      AtcTableArea);
  BAD(t.P[1].Pin = 212, AtcTablePinError);
  BAD(t.P[1].PinGroup = 7, AtcTablePinError);
  BAD(t.P[1].PinGroup = 1, AtcTablePinError); /* one pin, two groups */
  BAD(t.P[1].Address = 0x38, AtcTablePinError);
  BAD(t.P[1].Address = 0x80, AtcTablePinError);
  BAD(t.P[1].PipeInput[0] = 2, AtcTableUnknown);
  BAD(t.P[1].PipeInput[1] = 1, AtcTableUnknown);
  BAD(t.P[1].DartStream[0] = 16, AtcTableMemory);
  BAD(t.P[1].Tunables[AtcTunableCommonA].Count = 4, AtcTableTuning);
  BAD(t.P[1].Tunables[AtcTunableDpLane1].First = 5, AtcTableTuning);
  BAD(t.P[1].Tunables[AtcTunableCommonA].Count = 0, AtcTableTuning);
  BAD(t.T[0].offset = 0x4000, AtcTableTuning);
  BAD(t.T[2].offset = 0x4c000, AtcTableTuning);
  BAD(t.T[2].offset = 0x45002, AtcTableTuning);
  BAD(t.T[2].offset = 0xfffffffcu, AtcTableTuning);
  BAD(t.T[1].value = 0x80, AtcTableTuning);
  BAD(t.R[1].Guest = 0x0c000000, AtcTableMemory);
  BAD(t.R[1].Size = 0x30001000, AtcTableMemory);
  BAD(t.R[1].Size = 0xffffffffffffc000ull, AtcTableMemory);
  BAD(t.R[1].Guest = 0xf0000000u, AtcTableMemory);
  BAD(t.R[1].Physical = 0x8a8000000ull, AtcTableMemory);
  BAD(t.R[1].Physical = 0x4f0000000ull, AtcTableMemory); /* registers */
  /* A port of the hypervisor: the rest of its row is not looked at. */
  BAD(t.P[0].Owner = AtcOwnerHypervisor; t.P[0].Block[0].Base = 0, AtcTableOk);
#undef BAD
  /* Every single damaged byte is found. */
  MakeTable(&t);
  for (size_t i = 0; i < t.H.Length; i++) {
    ((uint8_t *)&t)[i] ^= 0x10;
    CHECK(AtcTableOpen(&table, &t, sizeof(t)) != AtcTableOk);
    ((uint8_t *)&t)[i] ^= 0x10;
  }
  CHECK(AtcTableOpen(&table, &t, sizeof(t.H) - 1u) == AtcTableShape);
  CHECK(AtcTableOpen(&table, &t, t.H.Length - 1u) == AtcTableShape);
  CHECK(AtcTableOpen(&table, &t, sizeof(t)) == AtcTableOk);
  CHECK(AtcTableFindUsb(&table, t.P[1].Block[AtcTableUsb].Base) == &t.P[1]);
  CHECK(AtcTableFindUsb(&table, 0x1234) == NULL);
  AtcTableTunables(&table, &t.P[1], &tune);
  CHECK(tune.axi2af.count == 1 && tune.axi2af.entries == &t.T[0]);
  CHECK(tune.lane_dp[1].entries == &t.T[3] && tune.common_b.count == 0);
  CHECK(AtcTableTranslate(&table, 0x0fffc000, 0x8000, &physical) == 0x4000 &&
        physical == 0x8afffc000ull);
  CHECK(AtcTableTranslate(&table, 0x40000000, 0x4000, &physical) == 0);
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

static uint32_t IoRead(void *c, ATC_BLOCK block, uint32_t offset) {
  (void)c;
  CHECK(Power);
  CHECK(block != AtcBlockUsb || Released());
  return ModelRead((uint32_t)block, offset);
}
static void IoWrite(void *c, ATC_BLOCK block, uint32_t offset, uint32_t v) {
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
u32 atcphy_read32(const volatile u8 *a) {
  uint64_t address = (uint64_t)(uintptr_t)a;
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
void atcphy_write32(volatile u8 *a, u32 v) {
  uint64_t address = (uint64_t)(uintptr_t)a;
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
void atcphy_delay(u32 us) { M.Clock += us; }
static int Allocated;
void *atcphy_allocate(size_t size) {
  Allocated++;
  return calloc(1, size);
}
void atcphy_free(void *memory) {
  Allocated--;
  free(memory);
}
void atcphy_log(const char *format, ...) { (void)format; }

static uint32_t DartRead(void *c, DCP_BLOCK_KIND block, uint32_t offset) {
  uint32_t *reg = c;

  (void)block;
  CHECK(Power && offset < 0x400);
  if (offset == 0x20)
    return 0;
  if (offset == 0x60)
    return DartLocked ? 1u << 15 : 0;
  return reg[offset / 4];
}
static void DartWrite(void *c, DCP_BLOCK_KIND block, uint32_t offset,
                      uint32_t v) {
  uint32_t *reg = c;

  (void)block;
  CHECK(Power && !Running() && offset < 0x400);
  reg[offset / 4] = v;
}

/* Device memory: a few pages. */
static int Pages, PagesLeft;
static uint64_t *PageCpu[200];
static bool AllocatePage(void *c, uint64_t **page, uint64_t *physical) {
  (void)c;
  if (PagesLeft-- <= 0)
    return false;
  for (int i = 0; i < 200; i++)
    if (!PageCpu[i]) {
      PageCpu[i] = *page = aligned_alloc(0x4000, 0x4000);
      memset(*page, 0, 0x4000);
      *physical = 0x900000000ull + (uint64_t)i * 0x4000;
      Pages++;
      return true;
    }
  return false;
}
static void FreePage(void *c, uint64_t *page, uint64_t physical) {
  size_t i = (size_t)((physical - 0x900000000ull) / 0x4000);

  (void)c;
  CHECK(i < 200 && PageCpu[i] == page);
  free(page);
  PageCpu[i] = NULL;
  Pages--;
}

/* What the device reaches at this address, 0 = nothing. */
static uint64_t Walk(uint32_t dart, uint32_t stream, uint64_t address) {
  uint32_t ttbr = Dart[dart][(0x200 + 16 * stream) / 4];
  uint64_t entry;
  uint64_t *table;

  if (Dart[dart][(0x100 + 4 * stream) / 4] != 1u << 7 || !(ttbr >> 31))
    return 0;
  table = PageCpu[(((uint64_t)(ttbr & 0x7fffffff) << 12) - 0x900000000ull) /
                  0x4000];
  entry = table[address >> 25];
  if (!(entry & 1))
    return 0;
  table = PageCpu[((entry & 0xffffffc000ull) - 0x900000000ull) / 0x4000];
  entry = table[address >> 14 & 2047];
  return entry & 1 ? (entry & 0xffffffc000ull) | (address & 0x3fff) : 0;
}

/* ---- one port ------------------------------------------------------------------ */

static BLOB Blob;
static ATC_TABLE Tab;
static ATC_BACKEND B;
static const ATC_OS_OPS Os = {AllocatePage, FreePage};

static ATC_BACKEND_CONFIG Config(void) {
  ATC_BACKEND_CONFIG c;

  memset(&c, 0, sizeof(c));
  MakeTable(&Blob);
  CHECK(AtcTableOpen(&Tab, &Blob, sizeof(Blob)) == AtcTableOk);
  c.Table = &Tab;
  c.Port = &Tab.Ports[1];
  c.Io = (ATC_IO){NULL, IoRead, IoWrite, Delay};
  for (int i = 0; i < 2; i++) {
    c.DartIo[i].Context = Dart[i];
    c.DartIo[i].Read32 = DartRead;
    c.DartIo[i].Write32 = DartWrite;
    c.DartIo[i].Delay = Delay;
  }
  c.Phy = (struct atcphy_regs){PHY(P_CORE), PHY(P_AXI), PHY(P_USB2),
                               PHY(P_PIPE), PHY(P_DP)};
  c.Os = &Os;
  return c;
}

/* As the firmware leaves it: USB 3 up, every DART stream in bypass. */
static void Machine(void) {
  ModelReset(0);
  memset(Phy, 0, sizeof(Phy));
  memset(Dart, 0, sizeof(Dart));
  Power = true;
  DartLocked = ApbStuck = false;
  PagesLeft = 200;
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

static void Begin(void) {
  ATC_BACKEND_CONFIG c = Config();

  Machine();
  CHECK(AtcBackendInit(&B, &c));
}

static void End(void) {
  CHECK(AtcBackendFree(&B));
  CHECK(Pages == 0 && Allocated == 0);
  CHECK(AtcBackendFree(&B)); /* twice does no harm */
}

static void Memory(void) {
  Where = "memory";
  Begin();
  CHECK(!AtcBackendDartReady(&B)); /* no memory known */
  /* Pieces as Windows reports them, with a page in common. */
  CHECK(AtcBackendAddMemory(&B, 0x1000, 0x9f000));
  CHECK(AtcBackendAddMemory(&B, 0xa1000, 0x2000));
  CHECK(AtcBackendAddMemory(&B, 0x0ffff000, 0x2000)); /* two ranges */
  CHECK(AtcBackendAddMemory(&B, 0x900000000ull, 0x10000000));
  CHECK(!AtcBackendAddMemory(&B, 0x3ffff000, 0x2000)); /* not in the table */
  CHECK(!AtcBackendAddMemory(&B, 0xfffffffffffff000ull, 0x2000));
  CHECK(AtcBackendTakeOver(&B));
  CHECK(AtcBackendDartReady(&B));
  for (uint32_t d = 0; d < 2; d++) {
    CHECK(Walk(d, d, 0x1000) == 0x8a0001000ull);
    CHECK(Walk(d, d, 0x0) == 0x8a0000000ull); /* same DART page */
    CHECK(Walk(d, d, 0xa3fff) == 0x8a00a3fffull);
    CHECK(Walk(d, d, 0xa4000) == 0);
    CHECK(Walk(d, d, 0x0fffc000) == 0x8afffc000ull);
    CHECK(Walk(d, d, 0x10000000) == 0x8c0000000ull);
    CHECK(Walk(d, d, 0x10004000) == 0);
    /* No other stream translates or passes. */
    for (uint32_t s = 0; s < 16; s++)
      if (s != d)
        CHECK(Dart[d][0x40 + s] == 0);
  }
  CHECK(!AtcBackendAddMemory(&B, 0x20000000, 0x1000)); /* too late */
  /* A lost power domain needs only the registers again. */
  memset(Dart, 0, sizeof(Dart));
  CHECK(AtcBackendDartReady(&B) && Walk(1, 1, 0x1000) == 0x8a0001000ull);
  End();
  CHECK(Dart[0][0x40] == 0 && Dart[1][0x41] == 0);

  /* Locked by somebody: not used, and the tables stay allocated. */
  Begin();
  CHECK(AtcBackendAddMemory(&B, 0, 0x4000));
  CHECK(AtcBackendTakeOver(&B));
  DartLocked = true;
  CHECK(!AtcBackendDartReady(&B));
  CHECK(!AtcBackendFree(&B) && Pages == 2 && Allocated == 0);
  for (int i = 0; i < 200; i++) {
    free(PageCpu[i]);
    PageCpu[i] = NULL;
  }
  Pages = 0;

  /* Out of memory at any point. */
  for (int left = 0; left < 3; left++) {
    ATC_BACKEND_CONFIG c = Config();

    Machine();
    PagesLeft = left;
    CHECK(AtcBackendInit(&B, &c) == (left > 0));
    if (left > 0)
      CHECK(AtcBackendAddMemory(&B, 0, 0x4000) == (left > 1));
    End();
  }
}

static void TakeOver(void) {
  Where = "take over";
  Begin();
  CHECK(AtcBackendTakeOver(&B));
  CHECK(!Released() && !PipeOnUsb3() && !PhyPowered() && !Running());
  CHECK(AtcBackendTakeOver(&B)); /* and once more, off already */
  End();
  /* The controller does not stop: nothing is touched. */
  Begin();
  M.StuckRun = true;
  M.Reg[M_USB][9] = 0;
  CHECK(!AtcBackendTakeOver(&B));
  CHECK(Released() && PipeOnUsb3() && PhyPowered());
  CHECK(AtcBackendFree(&B));
  CHECK(Pages == 0);
}

static void UpAndDown(void) {
  Where = "up and down";
  Begin();
  CHECK(AtcBackendAddMemory(&B, 0, 0x4000) && AtcBackendTakeOver(&B));
  CHECK(!AtcBackendXhciHalted(&B)); /* in reset: asks no register */
  AtcBackendXhciStop(&B);
  AtcBackendUsbDown(&B);
  CHECK(AtcBackendPhySet(&B, AxdPhyUsb3, false) && AtcBackendDartReady(&B));
  CHECK(AtcBackendUsbUp(&B, true));
  CHECK((Phy[P_USB2][2] >> 12 & 7u) == 7u && PipeOnUsb3());
  CHECK(!AtcBackendPhySet(&B, AxdPhyUsb2, false));
  CHECK(!AtcBackendPhySet(&B, AxdPhyOff, false) && Released() && PhyPowered());
  AtcBackendUsbDown(&B);
  CHECK(!Released() && !PipeOnUsb3());
  /* The core does not answer: down again without an access after the reset. */
  M.Reg[M_USB][0xc120 / 4] = 0;
  CHECK(AtcBackendPhySet(&B, AxdPhyOff, false));
  CHECK(AtcBackendPhySet(&B, AxdPhyUsb3, false));
  CHECK(!AtcBackendUsbUp(&B, true));
  AtcBackendUsbDown(&B);
  CHECK(!Released());
  CHECK(AtcBackendPhySet(&B, AxdPhyOff, false));
  End();
}

/* A PHY that fails half way really goes off again. */
static void PhyFails(void) {
  Where = "PHY fails";
  Begin();
  CHECK(AtcBackendTakeOver(&B));
  ApbStuck = true;
  CHECK(!AtcBackendPhySet(&B, AxdPhyUsb3, false));
  CHECK((Phy[P_CORE][0x20000 / 4] & 3u) != 0);
  ApbStuck = false;
  CHECK(AtcBackendPhySet(&B, AxdPhyOff, false));
  CHECK((Phy[P_CORE][0x20000 / 4] & 3u) == 0);
  CHECK(!AtcBackendPhySet(&B, (AXD_PHY_MODE)9, false));
  CHECK(AtcBackendPhySet(&B, AxdPhyDp4, true));
  CHECK(!AtcBackendRoute(&B, 1) && !AtcBackendRoute(&B, 4)); /* no such pipe */
  CHECK(AtcBackendRoute(&B, 0) && !AtcBackendRoute(&B, 0));
  CHECK(AtcBackendLinkRate(&B, 5400) && !AtcBackendLinkRate(&B, 5401));
  AtcBackendUnroute(&B);
  CHECK(M.Reg[M_XBAR][0x70 / 4] == 0 && M.Reg[M_XBAR][0x08 / 4] == 0);
  CHECK(AtcBackendPhySet(&B, AxdPhyOff, false));
  End();
}

/* ---- the port core on top -------------------------------------------------------- */

static ATC_PORT Port;
static char Log[4000];
static uint32_t Epoch;

static void Say(const char *text) {
  CHECK(strlen(Log) + strlen(text) + 2 < sizeof(Log));
  strcat(Log, text);
  strcat(Log, " ");
}
static uint64_t OpNow(void *c) {
  (void)c;
  return M.Clock + 1;
}
static bool OpRead(void *c, ATC_CONTROLLER *s) {
  return AtcBackendReadController(c, s);
}
static bool OpPhy(void *c, AXD_PHY_MODE mode, bool flipped) {
  return AtcBackendPhySet(c, mode, flipped);
}
static bool OpUsbUp(void *c, bool super) { return AtcBackendUsbUp(c, super); }
static void OpUsbDown(void *c) { AtcBackendUsbDown(c); }
static bool OpHalted(void *c) { return AtcBackendXhciHalted(c); }
static void OpStop(void *c) { AtcBackendXhciStop(c); }
static bool OpDart(void *c) { return AtcBackendDartReady(c); }
static void OpReport(void *c, bool host) {
  (void)c;
  Say(host ? "host" : "no-host");
  if (host) { /* the child: starts at once and uses its DMA */
    CHECK(Released() && Walk(0, 0, 0x1000) && Walk(1, 1, 0x1000));
    CHECK((M.Reg[M_USB][0xc110 / 4] >> 12 & 3u) == 1u);
    ModelWrite(M_USB, 0x20, 1);
  } else {
    ModelWrite(M_USB, 0x20, 0);
  }
  AtcPortRole(&Port, host);
}
static bool OpRoute(void *c, uint32_t pipe) { return AtcBackendRoute(c, pipe); }
static void OpUnroute(void *c) { AtcBackendUnroute(c); }
static bool OpRate(void *c, uint32_t mbps) {
  bool ok;

  RateChange = true;
  ok = AtcBackendLinkRate(c, mbps);
  RateChange = false;
  return ok;
}
static void OpEvent(void *c, const ATC_EVENT *e) {
  char text[32];

  (void)c;
  snprintf(text, sizeof(text), "%c%u",
           e->Kind == AtcEventAvailable  ? 'L'
           : e->Kind == AtcEventHpd      ? 'H'
           : e->Kind == AtcEventHpdPulse ? 'P'
           : e->Kind == AtcEventGoing    ? 'G'
                                         : 'A',
           (unsigned)e->Value);
  Say(text);
  Epoch = e->Epoch;
}
static const ATC_PORT_OPS PortOps = {OpNow,   OpRead,  OpPhy,     OpUsbUp,
                                     OpUsbDown, OpHalted, OpStop, OpDart,
                                     OpReport, OpRoute, OpUnroute, OpRate,
                                     OpEvent};

static void Pins(uint32_t status, uint32_t data) {
  uint32_t old = M.Data[0x1a][0];

  for (int i = 0; i < 4; i++) {
    M.Data[0x1a][i] = (uint8_t)(status >> 8 * i);
    M.Data[0x5f][i] = (uint8_t)(data >> 8 * i);
  }
  memset(M.Data[0x14], 0, 9);
  if ((old ^ status) & 1u)
    M.Data[0x14][0] = 2;
  M.Data[0x14][1] = 4;
  AtcPortControllerEvent(&Port);
}

static void Run(uint64_t time) {
  uint64_t end = M.Clock + time;

  while (M.Clock < end) {
    uint64_t next = AtcPortRun(&Port);

    memset(M.Data[0x14], 0, 9);
    M.Clock = next != 0 && next < end ? next : end;
  }
}

static void Request(ATC_REQUEST_KIND kind, uint32_t value) {
  ATC_REQUEST r;

  memset(&r, 0, sizeof(r));
  r.Kind = kind;
  r.Epoch = Epoch;
  r.Value = value;
  r.Link.Kind = AxdPhyOpSetLinkRate;
  r.Link.Value = value;
  AtcPortRequest(&Port, &r);
}

static void WholeLife(void) {
  ATC_PORT_CONFIG config = {&AxdHpmProfileCd321x, true, 0};

  Where = "whole life";
  Begin();
  CHECK(AtcBackendAddMemory(&B, 0x1000, 0x3ffff000));
  CHECK(AtcControllerStart(&B.Config.Io, 0x3f, B.Rows.Controller));
  CHECK(AtcBackendTakeOver(&B));
  AtcPortInit(&Port, &config, &PortOps, &B);
  AtcPortListen(&Port, true);
  Log[0] = 0;
  Run(1000 * MS);
  CHECK(strcmp(Log, "") == 0);

  /* The dock of EXP2396, plug upside down: two DP lanes and USB 3. */
  Pins(0x108282ff, 0x8573);
  Run(2000 * MS);
  CHECK(strcmp(Log, "host L2 H1 ") == 0);
  CHECK(Running() && PipeOnUsb3() && PhyPowered());
  CHECK(atcphy_get_mode(B.Phy) == ATCPHY_MODE_USB3_DP);
  CHECK(Phy[P_AXI][4] == 0x12 && Phy[P_CORE][0x45000 / 4] == 0x56);
  Request(AtcRequestAcquire, 0);
  Request(AtcRequestLink, 5400);
  CHECK(M.Reg[M_XBAR][0x60 / 4] == 0x00100100u && B.Input == 1);
  CHECK(strcmp(Log, "host L2 H1 A1 A1 ") == 0);

  /* Four lanes: USB 3 goes away, USB 2 stays possible. */
  Log[0] = 0;
  Pins(0x108282ff, 0x8553);
  Run(3000 * MS);
  CHECK(strcmp(Log, "G0 no-host host L4 H1 ") == 0);
  CHECK(atcphy_get_mode(B.Phy) == ATCPHY_MODE_DP && !PipeOnUsb3());
  CHECK(Running() && Released() && B.Input == ATC_CROSSBAR_NONE);

  /* Sleep with loss of power, the host stays. */
  Log[0] = 0;
  ModelWrite(M_USB, 0x20, 0);
  AtcPortSleep(&Port);
  Run(1000 * MS);
  CHECK(AtcPortIsOff(&Port) && !PhyPowered() && !Released());
  Power = false;
  M.Clock += 5000 * MS;
  Power = true;
  memset(Phy, 0, sizeof(Phy));
  memset(Dart, 0, sizeof(Dart));
  memset(M.Reg[M_PIPE], 0, sizeof(M.Reg[M_PIPE]));
  memset(M.Reg[M_XBAR], 0, sizeof(M.Reg[M_XBAR]));
  CHECK(AtcBackendTakeOver(&B));
  AtcPortWake(&Port);
  for (int i = 0; !AtcPortIsRestored(&Port); i++) {
    CHECK(i < 100);
    Run(1);
  }
  CHECK(Released() && PhyPowered() && Walk(0, 0, 0x1000));
  ModelWrite(M_USB, 0x20, 1);
  Run(1000 * MS);
  CHECK(strcmp(Log, "G0 L4 H1 ") == 0);

  Log[0] = 0;
  Pins(0x10828200, 0);
  Run(3000 * MS);
  CHECK(strcmp(Log, "G0 no-host ") == 0);
  CHECK(!Released() && !PhyPowered() && !PipeOnUsb3());
  End();
}

/* ---- the shared pin ------------------------------------------------------------- */

static void Pin(void) {
  ATC_IO io = {NULL, IoRead, IoWrite, Delay};
  ATC_LINE line;

  Where = "pin";
  Machine();
  M.Reg[M_PINS][104] = 3u << 1 | 1u << 16;  /* interrupt in group 1 */
  M.Reg[M_PINS][136] = 7u << 1;             /* off */
  M.Reg[M_PINS][196] = 1u << 1;             /* output */
  M.Reg[M_PINS][106] = 0x00a78121u;
  CHECK(AtcPinGroupFree(&io, 212, 106, 0));
  CHECK(!AtcPinGroupFree(&io, 212, 106, 1));
  AtcPinSet(&io, 106, 0, true);
  CHECK(M.Reg[M_PINS][106] == 0x00a08326u);
  AtcPinSet(&io, 106, 0, false);
  CHECK(M.Reg[M_PINS][106] == 0x00a0832eu);
  CHECK(!AtcPinFired(&io, 106, 0));
  M.Reg[M_PINS][0x80c / 4] = 1u << 10;
  CHECK(AtcPinFired(&io, 106, 0));
  AtcPinClear(&io, 106, 0);
  CHECK(M.Reg[M_PINS][0x80c / 4] == 1u << 10);

  Where = "line";
  memset(&line, 0, sizeof(line));
  CHECK(AtcLineFired(&line, true) == AtcLineNothing); /* nobody there */
  CHECK(AtcLineJoin(&line, 1) == AtcLineUnmask);
  CHECK(AtcLineJoin(&line, 2) == AtcLineNothing && !AtcLinePoll(&line));
  /* Unmasked only after both have looked. */
  CHECK(AtcLineFired(&line, true) == AtcLineMask && AtcLinePoll(&line));
  CHECK(AtcLineAsked(&line, 1, false) == AtcLineNothing);
  CHECK(AtcLineAsked(&line, 1, false) == AtcLineNothing);
  CHECK(AtcLineAsked(&line, 2, true) == AtcLineUnmask && !AtcLinePoll(&line));
  /* One leaves while the other has not looked. */
  CHECK(AtcLineFired(&line, true) == AtcLineMask);
  CHECK(AtcLineLeave(&line, 2) == AtcLineNothing);
  CHECK(AtcLineAsked(&line, 1, true) == AtcLineUnmask);
  /* A controller that is not ours holds the pin. */
  for (uint32_t i = 1; i <= ATC_LINE_EMPTY_LIMIT; i++) {
    CHECK(AtcLineFired(&line, true) == AtcLineMask);
    CHECK(AtcLineAsked(&line, 1, false) ==
          (i < ATC_LINE_EMPTY_LIMIT ? AtcLineUnmask : AtcLineNothing));
  }
  CHECK(AtcLinePoll(&line));
  CHECK(AtcLineLeave(&line, 1) == AtcLineMask);
  CHECK(AtcLineJoin(&line, 1) == AtcLineUnmask && !AtcLinePoll(&line));
  /* The line fires for another pin, for ever. */
  for (uint32_t i = 1; i < ATC_LINE_FOREIGN_LIMIT; i++)
    CHECK(AtcLineFired(&line, false) == AtcLineNothing);
  CHECK(AtcLineFired(&line, false) == AtcLineMask && AtcLinePoll(&line));
  CHECK(AtcLineFired(&line, false) == AtcLineNothing);
}

int main(void) {
  Table();
  Memory();
  TakeOver();
  UpAndDown();
  PhyFails();
  WholeLife();
  Pin();
  printf("OK\n");
  return 0;
}
