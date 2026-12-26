/* SPDX-License-Identifier: MIT */
/* The registers around a USB-C port: same writes as m1n1 (with a file name as
 * argument: the trace), and what happens when the hardware does not answer. */
#include "atc_hw.h"
#include "atc_hw_model.h"

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                  \
      abort();                                                                 \
    }                                                                          \
  } while (0)

static uint32_t Accesses;
static bool PausesToTrace;

static uint32_t IoRead(void *c, ATC_BLOCK block, uint32_t offset) {
  (void)c;
  Accesses++;
  return ModelRead((uint32_t)block, offset);
}
static void IoWrite(void *c, ATC_BLOCK block, uint32_t offset, uint32_t v) {
  (void)c;
  Accesses++;
  ModelWrite((uint32_t)block, offset, v);
}
static void IoDelay(void *c, uint32_t us) {
  (void)c;
  M.Clock += us;
  if (PausesToTrace)
    fprintf(M.Out, "pause %u\n", (unsigned)us);
}
static const ATC_IO Io = {NULL, IoRead, IoWrite, IoDelay};

void SideConnect(uint32_t output, uint32_t input) {
  PausesToTrace = true;
  CHECK(AtcCrossbarConnect(&Io, &AtcCrossbarT8103, output, input,
                           ATC_CROSSBAR_NONE));
  PausesToTrace = false;
}
void SideUsbStart(void) { CHECK(AtcUsbStartHost(&Io)); }
void SideUsbStop(void) { AtcUsbStop(&Io); }
int SideI2cRead(uint8_t address, uint8_t reg, uint8_t *data, size_t size) {
  return AtcI2cRead(&Io, address, reg, data, size) ? (int)size : -1;
}
int SideI2cWrite(uint8_t address, uint8_t reg, const uint8_t *data,
                 size_t size) {
  return AtcI2cWrite(&Io, address, reg, data, size) ? (int)size : -1;
}

/* ---- the bus --------------------------------------------------------------- */

static void Bus(void) {
  uint8_t data[64];
  uint64_t before;

  ModelReset(0);
  M.Size[0x1a] = 4;
  CHECK(AtcI2cRead(&Io, 0x3f, 0x1a, data, 4));
  CHECK(!AtcI2cRead(&Io, 0x3f, 0x1a, data, 0));
  CHECK(!AtcI2cRead(&Io, 0x3f, 0x1a, data, 65));
  CHECK(!AtcI2cWrite(&Io, 0x3f, 0x1a, data, 0));
  /* The device has less than wanted: no half data. */
  M.Size[0x1a] = 3;
  memset(M.Data[0x1a], 0xaa, 4);
  memset(data, 0x55, sizeof(data));
  CHECK(!AtcI2cRead(&Io, 0x3f, 0x1a, data, 4));
  CHECK(data[0] == 0 && data[3] == 0);
  /* Nobody at this address: an error after a limited time. */
  before = M.Clock;
  CHECK(!AtcI2cRead(&Io, 0x38, 0x1a, data, 4));
  CHECK(M.Clock - before <= 110000);
  /* The next transfer works. */
  M.Size[0x1a] = 4;
  CHECK(AtcI2cRead(&Io, 0x3f, 0x1a, data, 4) && data[3] == 0xaa);
  /* The bus stays busy: nothing is written into it. */
  M.StuckBusy = true;
  before = M.Clock;
  Accesses = 0;
  M.Transfers = 0;
  CHECK(!AtcI2cRead(&Io, 0x3f, 0x1a, data, 4));
  CHECK(!AtcI2cWrite(&Io, 0x3f, 0x1a, data, 4));
  CHECK(M.Transfers == 0 && M.Clock - before <= 110000);
}

/* ---- the controller -------------------------------------------------------- */

static void ControllerModel(void) {
  ModelReset(0);
  M.Size[0x14] = M.Size[0x16] = M.Size[0x18] = 9;
  M.Size[0x1a] = M.Size[0x5f] = M.Size[0x08] = 4;
  M.Size[0x20] = 1;
}

static void Controller(void) {
  const AXD_HPM_PROFILE *cd = &AxdHpmProfileCd321x;
  uint32_t status, data;
  bool plug, event, pending, any;

  ControllerModel();
  CHECK(AtcControllerStart(&Io, 0x3f, cd));
  /* Bits 1, 9 and 10: plug, power status, data status. */
  CHECK(M.Data[0x16][0] == 0x02 && M.Data[0x16][1] == 0x06);
  for (int i = 2; i < 9; i++)
    CHECK(M.Data[0x16][i] == 0);
  CHECK(M.Data[0x08][0] == 0); /* it was awake: no command */

  /* Nothing pending: nothing is cleared. */
  memset(M.Data[0x18], 0xee, 9);
  CHECK(AtcControllerPending(&Io, 0x3f, cd, &pending) && !pending);
  CHECK(AtcControllerRead(&Io, 0x3f, cd, &status, &data, &plug, &event, &any));
  CHECK(!plug && !event && !any && M.Data[0x18][0] == 0xee);

  /* A masked event does not hold the line. */
  M.Data[0x14][2] = 0x10;
  CHECK(AtcControllerPending(&Io, 0x3f, cd, &pending) && !pending);

  /* What was read is cleared, nothing else. */
  M.Data[0x14][0] = 0x02;
  M.Data[0x14][1] = 0x04;
  memcpy(M.Data[0x1a], (uint8_t[]){0xff, 0x82, 0x82, 0x10}, 4);
  memcpy(M.Data[0x5f], (uint8_t[]){0x73, 0x85, 0, 0}, 4);
  CHECK(AtcControllerPending(&Io, 0x3f, cd, &pending) && pending);
  CHECK(AtcControllerRead(&Io, 0x3f, cd, &status, &data, &plug, &event, &any));
  CHECK(plug && event && any && status == 0x108282ffu && data == 0x8573u);
  CHECK(memcmp(M.Data[0x18], M.Data[0x14], 9) == 0);

  /* The power status alone: the pin had a reason. */
  memset(M.Data[0x14], 0, 9);
  M.Data[0x14][1] = 0x02;
  CHECK(AtcControllerRead(&Io, 0x3f, cd, &status, &data, &plug, &event, &any));
  CHECK(!plug && !event && any);
  M.Data[0x14][0] = 0x02;
  M.Data[0x14][1] = 0x04;

  /* The bus fails after the events were cleared: they are not lost. */
  for (uint32_t fail = 1; fail <= 5; fail++) {
    M.Transfers = 0;
    M.Silent = fail;
    memset(M.Data[0x18], 0, 9);
    plug = event = true;
    pending = AtcControllerRead(&Io, 0x3f, cd, &status, &data, &plug, &event, &any);
    /* 1 events, 2 clear, 3 status, 4 data status; a write to a silent device
     * is not noticed, but the reads after it are. */
    CHECK(pending == (fail == 5));
    CHECK(plug == (fail > 1) && event == (fail > 1));
    CHECK(fail < 3 || M.Data[0x18][0] == 0x02);
  }
  M.Silent = 0;
  CHECK(AtcControllerStop(&Io, 0x3f, cd));
  CHECK(M.Data[0x16][0] == 0 && M.Data[0x16][1] == 0);
}

static void ControllerAsleep(void) {
  const AXD_HPM_PROFILE *cd = &AxdHpmProfileCd321x;
  uint64_t before;

  /* Asleep and deaf: the command is never finished. */
  ControllerModel();
  M.Data[0x20][0] = 3;
  before = M.Clock;
  CHECK(!AtcControllerStart(&Io, 0x3f, cd));
  CHECK(memcmp(M.Data[0x08], "SSPS", 4) == 0 && M.Data[0x09][0] == 0);
  CHECK(M.Clock - before >= 400000 && M.Clock - before < 5000000);
  CHECK(M.Data[0x16][0] == 0); /* no interrupts from it */
  /* The mask does not arrive. */
  ControllerModel();
  M.Silent = 2;
  CHECK(!AtcControllerStart(&Io, 0x3f, cd));
}

/* ---- the crossbar ---------------------------------------------------------- */

static uint32_t X(uint32_t offset) { return M.Reg[M_XBAR][offset / 4]; }

static void Crossbar(void) {
  const ATC_CROSSBAR_ROW *row = &AtcCrossbarT8103;
  char line[40];
  FILE *f;

  /* Documented order: the output first, then its input, then the selection. */
  static const uint32_t order[] = {0x048, 0x04c, 0x040, 0x070, 0x004, 0x028,
                                   0x008, 0x02c, 0x000, 0x020, 0x050, 0x060};
  ModelReset(0);
  CHECK(AtcCrossbarConnect(&Io, row, ATC_CROSSBAR_PHY, 1, ATC_CROSSBAR_NONE));
  CHECK(X(0x060) == 0x00100100u && X(0x070) == 0x100u && X(0x02c) == 4u);
  f = tmpfile();
  CHECK(f != NULL);
  M.Out = f;
  CHECK(AtcCrossbarDisconnect(&Io, row, ATC_CROSSBAR_PHY, 1));
  M.Out = NULL;
  rewind(f);
  for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
    CHECK(fgets(line, sizeof(line), f));
    CHECK(strtoul(line + 2, NULL, 16) == order[i]);
  }
  CHECK(!fgets(line, sizeof(line), f));
  fclose(f);
  CHECK(X(0x048) == 0x100u && X(0x04c) == 0 && X(0x040) == 0 && X(0x070) == 0);
  CHECK(X(0x004) == 2u && X(0x028) == 2u && X(0x008) == 0 && X(0x02c) == 0);
  CHECK(X(0x000) == 0 && X(0x020) == 0 && X(0x050) == 0 && X(0x060) == 0);

  /* Another input: the old one ends stopped, the new one runs. */
  CHECK(AtcCrossbarConnect(&Io, row, ATC_CROSSBAR_PHY, 0, ATC_CROSSBAR_NONE));
  CHECK(AtcCrossbarConnect(&Io, row, ATC_CROSSBAR_PHY, 1, 0));
  CHECK(X(0x008) == 2u && X(0x02c) == 4u && X(0x050) == 2u && X(0x000) == 2u);
  CHECK(X(0x004) == 1u && X(0x028) == 1u && X(0x060) == 0x00100100u);

  /* The other outputs keep their state. */
  ModelReset(0);
  CHECK(AtcCrossbarConnect(&Io, row, 1, 0, ATC_CROSSBAR_NONE));
  CHECK(AtcCrossbarConnect(&Io, row, ATC_CROSSBAR_PHY, 1, ATC_CROSSBAR_NONE));
  CHECK(AtcCrossbarDisconnect(&Io, row, ATC_CROSSBAR_PHY, 1));
  CHECK(X(0x070) == 1u && X(0x050) == 1u && X(0x040) == 1u && X(0x008) == 1u);

  /* What does not exist is refused before the first access. */
  Accesses = 0;
  CHECK(!AtcCrossbarConnect(&Io, row, 3, 0, ATC_CROSSBAR_NONE));
  CHECK(!AtcCrossbarConnect(&Io, row, 0, 2, ATC_CROSSBAR_NONE));
  CHECK(!AtcCrossbarConnect(&Io, row, 0, 0, 2));
  CHECK(!AtcCrossbarDisconnect(&Io, row, 3, 0));
  CHECK(Accesses == 0);
}

/* ---- the USB controller ----------------------------------------------------- */

static void Usb(void) {
  uint64_t before;

  ModelReset(0);
  M.Reg[M_USB][0xc120 / 4] = 0xffffffffu; /* no power */
  M.Reg[M_USB][0] = 0xffffffffu;
  Accesses = 0;
  CHECK(!AtcUsbStartHost(&Io) && Accesses == 1);
  CHECK(!AtcXhciHalted(&Io));
  AtcXhciStop(&Io);
  CHECK(M.Reg[M_USB][0xfc / 4] == 0);

  ModelReset(0);
  M.Reg[M_USB][0xc120 / 4] = 0x5533180au;
  M.StuckReset = true;
  before = M.Clock;
  CHECK(!AtcUsbStartHost(&Io));
  CHECK(M.Clock - before >= 100000 && M.Clock - before < 120000);
  CHECK(M.Reg[M_USB][0xc110 / 4] == 0);

  ModelReset(0);
  CHECK(!AtcXhciHalted(&Io)); /* no xHCI: nothing is proven */
  M.Reg[M_USB][0] = 0x01000020u;
  M.Reg[M_USB][9] = 1;
  CHECK(AtcXhciHalted(&Io));
  ModelWrite(M_USB, 0x20, 0x5);
  CHECK(!AtcXhciHalted(&Io));
  M.StuckRun = true;
  AtcXhciStop(&Io);
  CHECK(!AtcXhciHalted(&Io) && M.Reg[M_USB][8] == 4); /* run is off, not halted */
  M.StuckRun = false;
  AtcXhciStop(&Io);
  CHECK(AtcXhciHalted(&Io));
}

int main(int argc, char **argv) {
  if (argc == 2) {
    FILE *f = fopen(argv[1], "w");

    CHECK(f != NULL);
    ModelTrace(f);
    return fclose(f);
  }
  Bus();
  Controller();
  ControllerAsleep();
  Crossbar();
  Usb();
  printf("OK\n");
  return 0;
}
