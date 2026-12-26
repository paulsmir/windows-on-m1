/* SPDX-License-Identifier: MIT */
/*
 * Table, PHY, USB controller, crossbar, DARTs and port controller joined, then
 * driven by the port core.  Registers are a model that knows a few rules of
 * the hardware and aborts when one is broken.
 */
#include "atc_backend.h"
#include "atc_machine_model.h"
#include "atc_line.h"
#include "atcphy_compat.h"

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

u32 atcphy_read32(const volatile u8 *a) {
  return PhyRead((uint64_t)(uintptr_t)a);
}
void atcphy_write32(volatile u8 *a, u32 v) {
  PhyWrite((uint64_t)(uintptr_t)a, v);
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

static uint64_t *TableAt(uint64_t physical) {
  return PageCpu[(physical - 0x900000000ull) / 0x4000];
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
  c.Io = (ATC_IO){NULL, BlockRead, BlockWrite, Delay};
  for (int i = 0; i < 2; i++) {
    c.DartIo[i].Context = Dart[i];
    c.DartIo[i].Read32 = DartRegRead;
    c.DartIo[i].Write32 = DartRegWrite;
    c.DartIo[i].Delay = Delay;
  }
  c.Phy = (struct atcphy_regs){PHY(P_CORE), PHY(P_AXI), PHY(P_USB2),
                               PHY(P_PIPE), PHY(P_DP)};
  c.Os = &Os;
  return c;
}

static void Begin(void) {
  ATC_BACKEND_CONFIG c = Config();

  Machine();
  PagesLeft = 200;
  CHECK(AtcBackendInit(&B, &c));
}

static void End(void) {
  CHECK(AtcBackendDartClose(&B) && AtcBackendFree(&B));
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
  CHECK(!AtcBackendDartClose(&B) && !AtcBackendFree(&B) && Pages == 2 && Allocated == 0);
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
  /* The power goes while everything is still up. */
  Begin();
  CHECK(AtcBackendAddMemory(&B, 0, 0x4000) && AtcBackendTakeOver(&B));
  CHECK(AtcBackendPhySet(&B, AxdPhyUsb3, false) && AtcBackendDartReady(&B));
  CHECK(AtcBackendUsbUp(&B, true));
  memset(M.Reg[M_PIPE], 0, sizeof(M.Reg[M_PIPE]));
  memset(M.Reg[M_USB], 0, sizeof(M.Reg[M_USB]));
  memset(Phy, 0, sizeof(Phy));
  memset(Dart, 0, sizeof(Dart));
  CHECK(AtcBackendTakeOver(&B));
  CHECK(AtcBackendPhySet(&B, AxdPhyUsb3, false));
  End();
  /* The controller does not stop: nothing is touched. */
  Begin();
  M.StuckRun = true;
  M.Reg[M_USB][9] = 0;
  CHECK(!AtcBackendTakeOver(&B));
  CHECK(Released() && PipeOnUsb3() && PhyPowered());
  CHECK(AtcBackendDartClose(&B) && AtcBackendFree(&B));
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
  Cable(status, data);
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
  ATC_IO io = {NULL, BlockRead, BlockWrite, Delay};
  ATC_LINE line;

  Where = "pin";
  Machine();
  PagesLeft = 200;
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
