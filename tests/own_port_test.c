/* SPDX-License-Identifier: MIT */
/*
 * The Windows part of a port that this driver owns (own_port.c), with the
 * real core and hardware code, on the register model and a model of the kernel
 * calls: whole lives, the shared pin, sleep, the display driver, and a failure
 * of every call that can fail.
 */
#include "nt_model.h"

#include "atc_machine_model.h"

#include "../drivers/apple-typec/windows/src/own_port.c"

#define DIRQL 7
#define DOCK 0x108282ffu

static BLOB Blob;
/* Two devices on one pin and one bus.  What belongs to one port is swapped when
 * the other one has its turn. */
static OWN_PORT Owns[2];
#define Own (Owns[NtDevice])
#define ROW (Blob.P[NtDevice])
static struct {
  bool Connected;    /* the interrupt */
  bool Child, Coming, Leaving, SlowRelease, NoRelease;
  uint32_t Reports, Isrs;
  char Log[2000];
  uint32_t Epoch;
  bool Going;
  uint64_t GoingAt;
  uint32_t Mapped;
  uint32_t GaveUp; /* reported the interrupt inactive */
  bool Foreign; /* a controller that nobody may ask holds the pin */
  bool Deaf;    /* the port controller does not answer */
} Ts[2];
#define T (Ts[NtDevice])
static bool Two; /* else only device 1 */

static void Say(const char *format, unsigned value) {
  size_t n = strlen(T.Log);

  CHECK(n + 16 < sizeof(T.Log));
  snprintf(T.Log + n, sizeof(T.Log) - n, format, value);
}
#define EXPECT(text)                                                           \
  do {                                                                         \
    if (strcmp(T.Log, text) != 0)                                              \
      fprintf(stderr, "log: %s\n", T.Log);                                     \
    CHECK(strcmp(T.Log, text) == 0);                                           \
    T.Log[0] = 0;                                                              \
  } while (0)

/* ---- registers ---- */

static uint64_t *TableAt(uint64_t physical) {
  uint64_t *table = (uint64_t *)(void *)NtPhysical(physical);

  CHECK(table && physical % 0x4000 == 0);
  return table;
}
static uint64_t NtClock(void) { return M.Clock + 1000000; }

static struct SLOT {
  uint32_t Reg[M_BLOCKS][0x4000];
  uint8_t Data[256][65], Size[256], Address;
  uint32_t Phy[P_COUNT][0x4c000 / 4], Dart[2][0x400 / 4];
  bool StuckRun;
} Slot[2];
static void Swap(struct SLOT *s, bool save) {
#define SWAP(a, b) (save ? memcpy((a), (b), sizeof(a)) : memcpy((b), (a), sizeof(a)))
  SWAP(s->Reg[M_USB], M.Reg[M_USB]);
  SWAP(s->Reg[M_XBAR], M.Reg[M_XBAR]);
  SWAP(s->Reg[M_PIPE], M.Reg[M_PIPE]);
  SWAP(s->Data, M.Data);
  SWAP(s->Size, M.Size);
  SWAP(s->Phy, Phy);
  SWAP(s->Dart, Dart);
#undef SWAP
}
static void Select(int device) {
  CHECK(Nt.Mutexes == 0);
  if (device == NtDevice)
    return;
  Swap(&Slot[NtDevice], true);
  Swap(&Slot[device], false);
  NtDevice = device;
  M.Silent = T.Deaf ? M.Transfers + 1 : 0;
  M.Address = device ? 0x3f : 0x38;
}
/* The other device does something, then this one goes on. */
#define OTHER(what)                                                            \
  do {                                                                         \
    int here = NtDevice;                                                       \
    if (Two) {                                                                 \
      Select(!here);                                                           \
      what;                                                                    \
      Select(here);                                                            \
    }                                                                          \
  } while (0)

/* A mapped address: block number + 1 in the upper half. */
static void *NtMap(uint64_t base, uint64_t size) {
  for (uint32_t i = 0; i < AtcTableBlockCount; i++)
    if (ROW.Block[i].Base == base) {
      CHECK(ROW.Block[i].Size == size && !(T.Mapped & 1u << i));
      T.Mapped |= 1u << i;
      return (void *)((uintptr_t)(i + 1) << 32);
    }
  abort();
}
static void NtUnmap(void *address, uint64_t size) {
  uint32_t i = (uint32_t)((uintptr_t)address >> 32) - 1;

  CHECK(ROW.Block[i].Size == size && (T.Mapped & 1u << i));
  T.Mapped &= ~(1u << i);
}
static const int PhyOf[AtcTableBlockCount] = {
    [AtcTablePipe] = P_PIPE,       [AtcTablePhyCore] = P_CORE, [AtcTablePhyAxi] = P_AXI,
    [AtcTablePhyUsb2] = P_USB2,    [AtcTablePhyDp] = P_DP};

static void Bus(uint32_t block) {
  /* I2C and PHY only from the worker's level, the bus only under its lock. */
  CHECK(block == AtcTablePins || Nt.Irql <= APC_LEVEL);
  CHECK((block == AtcTableI2c) == (Nt.Mutexes != 0) || block == AtcTablePins);
}
static uint32_t NtRead(uintptr_t address) {
  uint32_t block = (uint32_t)(address >> 32) - 1, offset = (uint32_t)address;

  CHECK(block < AtcTableBlockCount && (T.Mapped & 1u << block));
  Bus(block);
  if (block == AtcTablePipe && offset == 0x1c)
    return BlockRead(NULL, AtcBlockPipe, offset);
  if (block < AtcTablePipe)
    return BlockRead(NULL, (ATC_BLOCK)block, offset);
  if (block >= AtcTableDart0)
    return DartRegRead(Dart[block - AtcTableDart0], DcpBlockDisplayDart, offset);
  return PhyRead(PHY(PhyOf[block]) + offset);
}
static void NtWrite(uintptr_t address, uint32_t value) {
  uint32_t block = (uint32_t)(address >> 32) - 1, offset = (uint32_t)address;

  CHECK(block < AtcTableBlockCount && (T.Mapped & 1u << block));
  Bus(block);
  if (block == AtcTablePins && offset == 0x80c) {
    CHECK(Power && value == 1u << 10);
    M.Reg[M_PINS][0x80c / 4] &= ~value;
  } else if (block < AtcTablePipe) {
    BlockWrite(NULL, (ATC_BLOCK)block, offset, value);
  } else if (block >= AtcTableDart0) {
    DartRegWrite(Dart[block - AtcTableDart0], DcpBlockDisplayDart, offset, value);
  } else {
    PhyWrite(PHY(PhyOf[block]) + offset, value);
  }
}

/* ---- the rest of the machine ---- */

/* The port controller: what was cleared is gone; its line is a level. */
static bool ControllerLine(void) {
  bool active = T.Foreign;

  for (int i = 0; i < 8; i++) {
    M.Data[0x14][i] &= (uint8_t)~M.Data[0x18][i];
    M.Data[0x18][i] = 0;
    active = active || (M.Data[0x14][i] & M.Data[0x16][i]);
  }
  return active;
}

static bool OnePin(void) {
  KIRQL old = Nt.Irql;

  CHECK(Nt.Locks == 0);
  T.Isrs++;
  Nt.Irql = DIRQL;
  CHECK(OwnIsr(&Own));
  Nt.Irql = old;
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 7u); /* masked */
  return true;
}

static bool Interrupt(void) {
  uint32_t pin = M.Reg[M_PINS][106];
  bool worked = false, active, connected;

  if (!Power)
    return false;
  active = ControllerLine();
  OTHER(active = ControllerLine() || active);
  if (active)
    M.Reg[M_PINS][0x80c / 4] |= 1u << 10; /* masked or not */
  if (!(M.Reg[M_PINS][0x80c / 4] & 1u << 10) || (pin >> 1 & 7u) != 3u)
    return false;
  connected = T.Connected;
  if (!connected) /* any device of the line is good */
    OTHER(worked = T.Connected ? OnePin() : false);
  else
    worked = OnePin();
  return worked;
}
static bool World(void) {
  if (T.Coming) {
    T.Coming = false;
    T.Child = true;
    OwnSetRole(&Own, TRUE);
    CHECK(Released() && Walk(0, 0, 0x1000) == 0x8a0001000ull && Walk(1, 1, 0x1000));
    ModelWrite(M_USB, 0x20, 1);
    return true;
  }
  if (T.Leaving) {
    T.Leaving = T.Child = false;
    ModelWrite(M_USB, 0x20, 0);
    OwnSetRole(&Own, FALSE);
    return true;
  }
  if (T.Going && !T.NoRelease && NtClock() >= T.GoingAt + (T.SlowRelease ? 50000 : 0)) {
    const APPLE_PORT_INTERFACE *i = (const APPLE_PORT_INTERFACE *)NtInterface;

    T.Going = false;
    Say("r%u ", (unsigned)(i->Release(i->Header.Context, T.Epoch) == STATUS_SUCCESS));
    return true;
  }
  return false;
}

static VOID WdfInterruptReportInactive(WDFINTERRUPT i) {
  CHECK(i == &Own && NtIsWorker && T.Connected && Nt.Irql == 0);
  T.Connected = false;
  T.GaveUp++;
}

static void (*Between)(void); /* once, while a callback of the driver waits */
static void NtAdvance(uint64_t us, bool passive) {
  M.Clock += us;
  if (passive && !NtIsWorker) { /* somebody else's turn */
    if (Between) {
      Between();
      Between = NULL;
    }
    if (Interrupt())
      KeFlushQueuedDpcs();
    World();
    NtRunWorker();
    OTHER(World(); NtRunWorker());
  }
}

static void UrsReportHardwareEvent(WDFDEVICE d, URS_HARDWARE_EVENT e) {
  CHECK(d == &Own && NtSelf == &NtWorker && Nt.Irql == 0);
  T.Reports++;
  if (e == UrsHardwareEventPortTypeDfp) {
    Say("host ", 0);
    CHECK(!T.Child);
    T.Coming = true;
  } else {
    Say("no-host ", 0);
    T.Leaving = T.Child;
    T.Coming = false;
  }
}

static void Pump(uint64_t us) {
  uint64_t end = NtClock() + us;
  uint32_t guard = 0;

  while (NtClock() < end) {
    uint64_t next = end;
    bool worked;

    CHECK(++guard < 200000);
    if (Interrupt())
      KeFlushQueuedDpcs();
    if (T.Deaf)
      M.Silent = M.Transfers + 1;
    if (NtRunWorker() || World())
      continue;
    worked = false;
    OTHER(worked = NtRunWorker() || World());
    if (worked)
      continue;
    if (Power && Interrupt()) {
      KeFlushQueuedDpcs();
      continue;
    }
    for (int i = !Two; i < 2; i++) {
      if (NtWorkers[i].Routine && NtWorkers[i].Until && NtWorkers[i].Until < next)
        next = NtWorkers[i].Until;
      if (Ts[i].Going && !Ts[i].NoRelease && Ts[i].GoingAt + 50000 < next &&
          Ts[i].GoingAt + 50000 > NtClock())
        next = Ts[i].GoingAt + 50000;
    }
    M.Clock += next > NtClock() ? next - NtClock() : 1;
  }
}

/* ---- one life ---- */

static struct { ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR D[16]; } Resources;

static void AddArea(uint64_t base, uint64_t size) {
  CM_PARTIAL_RESOURCE_DESCRIPTOR *d = &Resources.D[Resources.Count++];

  d->Type = CmResourceTypeMemory;
  d->u.Memory.Start.QuadPart = (LONGLONG)base;
  d->u.Memory.Length = (ULONG)size;
}

static void MakeResources(void) {
  memset(&Resources, 0, sizeof(Resources));
  Resources.Count = 1;
  Resources.D[0].Type = CmResourceTypeInterrupt;
  Resources.D[0].u.Interrupt.Level = DIRQL;
  AddArea(ROW.Block[AtcTableUsb].Base + 0xc000, ROW.Block[AtcTableUsb].Size - 0xc000);
  for (uint32_t i = AtcTableCrossbar; i < AtcTableBlockCount; i++)
    if (i != AtcTablePins)
      AddArea(ROW.Block[i].Base, ROW.Block[i].Size);
}

static void Boot(void) {
  memset(&G, 0, sizeof(G));
  memset(&Nt, 0, sizeof(Nt));
  memset(Ts, 0, sizeof(Ts));
  memset(Owns, 0, sizeof(Owns));
  memset(NtWorkers, 0, sizeof(NtWorkers));
  Two = false;
  memset(NtMemory, 0, sizeof(NtMemory));
  Machine();
  MakeTable(&Blob);
  Blob.P[0].Owner = AtcOwnerHypervisor; /* only one device in this model */
  Sum(&Blob);
  NtTable = &Blob;
  NtTableSize = Blob.H.Length;
  NtSwitch[0] = NtSwitch[1] = NtSwitch[2] = 1;
  NtMemory[0].BaseAddress.QuadPart = 0x1000;
  NtMemory[0].NumberOfBytes.QuadPart = 0x3ffff000;
  NtMemory[1].BaseAddress.QuadPart = 0x900000000;
  NtMemory[1].NumberOfBytes.QuadPart = 0x100000000;

  NtDevice = 1;
  MakeResources();
}

static atc_mode AddDevice(void) {
  const ATC_TABLE_PORT *row;
  atc_mode mode;

  CHECK(OwnPortCreate(&Own, &Own) == STATUS_SUCCESS);
  Own.Interrupt = &Own;
  Own.Host.base = ROW.Block[AtcTableUsb].Base;
  Own.Host.size = 0xc000;
  mode = OwnChooseMode(Own.Host.base, &row);
  if (mode == ATC_MODE_OWN)
    Own.Row = row;
  return mode;
}

static atc_mode Add(void) {
  CHECK(OwnDriverLoad(NULL) == STATUS_SUCCESS);
  return AddDevice();
}

static NTSTATUS PowerUp(void) {
  NTSTATUS status = OwnD0Entry(&Own);

  if (NT_SUCCESS(status)) {
    T.Connected = true;
    OwnInterruptConnected(&Own, TRUE);
  }
  return status;
}
static void PowerDown(void) {
  OwnInterruptConnected(&Own, FALSE);
  T.Connected = false;
  OwnD0Exit(&Own);
  CHECK((M.Data[0x16][0] | M.Data[0x16][1]) == 0); /* the pin is free of us */
  CHECK(DartLocked || !Own.Backend.DartWritten || (Dart[0][0x40] | Dart[1][0x41]) == 0);
}

static void Start(void) {
  CHECK(Add() == ATC_MODE_OWN);
  CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
  CHECK(PowerUp() == STATUS_SUCCESS);
}
static void NothingLeft(int32_t contiguous) {
  OwnDriverUnload();
  CHECK(Nt.Allocated == 0 && Nt.Contiguous == contiguous && Nt.References == 0);
  CHECK(T.Mapped == 0 && Nt.Locks == 0 && Nt.WaitLocks == 0 && Nt.Mutexes == 0 && Nt.Irql == 0);
  for (int i = 0; i < 128; i++) {
    free(NtRun[i].Cpu);
    NtRun[i].Cpu = NULL;
  }
}
/* Windows removes the child before its parent. */
static void RemoveDevice(void) {
  if (T.Child)
    ModelWrite(M_USB, 0x20, 0);
  T.Child = T.Coming = false;
  PowerDown();
  CHECK(!Released() && !PhyPowered() && !PipeOnUsb3());
  OwnRelease(&Own);
}
static void Remove(void) {
  RemoveDevice();
  NothingLeft(0);
}

static const APPLE_PORT_INTERFACE *Interface(void) {
  return (const APPLE_PORT_INTERFACE *)NtInterface;
}
static VOID Listener(PVOID context, const APPLE_PORT_EVENT *e) {
  const APPLE_PORT_INTERFACE *i = Interface();
  static const char *const text[] = {"", "L%u ", "H%u ", "P%u ", "G%u "};

  CHECK(context == &T && Nt.Irql == 0);
  CHECK(e->Port == ROW.Port);
  Say(text[e->Kind], e->Value);
  T.Epoch = e->Epoch;
  if (e->Kind == ApplePortEventGoing) {
    CHECK(e->Deadline > NtClock());
    T.Going = true;
    T.GoingAt = NtClock();
  }
  /* Forbidden, and harmless. */
  CHECK(i->Release(i->Header.Context, e->Epoch) == STATUS_POSSIBLE_DEADLOCK);
  CHECK(i->Listen(i->Header.Context, NULL, NULL) == STATUS_POSSIBLE_DEADLOCK);
}

static void Life(void) {
  const APPLE_PORT_INTERFACE *i;

  Where = "life";
  Boot();
  Cable(0, 0);
  Start();
  i = Interface();
  CHECK(i->Header.Version == 1 && i->Header.Size == sizeof(*i));
  i->Header.InterfaceReference(i->Header.Context);
  CHECK(i->Listen(i->Header.Context, Listener, &T) == STATUS_SUCCESS);
  CHECK(i->Listen(i->Header.Context, Listener, &T) == STATUS_SHARING_VIOLATION);
  Pump(3000 * MS);
  EXPECT("");

  Cable(DOCK, 0x8573);
  Pump(3000 * MS);
  EXPECT("host L2 H1 ");
  CHECK(T.Child && Running() && T.Isrs == 1);
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 3u); /* open again */
  CHECK(NtWorker.Until == 0);                 /* nothing to do: no wake-ups */
  CHECK(i->Acquire(i->Header.Context, T.Epoch + 1, 0) == STATUS_REQUEST_NOT_ACCEPTED);
  CHECK(i->Acquire(i->Header.Context, T.Epoch, 1) == STATUS_REQUEST_NOT_ACCEPTED);
  CHECK(i->Acquire(i->Header.Context, T.Epoch, 0) == STATUS_SUCCESS);
  CHECK(M.Reg[M_XBAR][0x60 / 4] != 0);
  RateChange = true;
  CHECK(i->Link(i->Header.Context, T.Epoch, AxdPhyOpSetLinkRate, 5400, 0) == STATUS_SUCCESS);
  RateChange = false;
  Nt.Irql = 1;
  CHECK(i->Release(i->Header.Context, T.Epoch) == STATUS_INVALID_DEVICE_STATE);
  Nt.Irql = 0;

  /* Sleep with a claimed display; the power goes. */
  T.SlowRelease = true;
  ModelWrite(M_USB, 0x20, 0);
  PowerDown();
  EXPECT("G0 r1 ");
  CHECK(!Released() && !PhyPowered() && M.Reg[M_XBAR][0x70 / 4] == 0);
  CHECK(i->Acquire(i->Header.Context, T.Epoch, 0) == STATUS_DEVICE_NOT_READY);
  Power = false;
  Pump(10000 * MS);
  Power = true;
  memset(Phy, 0, sizeof(Phy));
  memset(Dart, 0, sizeof(Dart));
  memset(M.Reg[M_PIPE], 0, sizeof(M.Reg[M_PIPE]));
  memset(M.Reg[M_XBAR], 0, sizeof(M.Reg[M_XBAR]));
  CHECK(PowerUp() == STATUS_SUCCESS);
  CHECK(Released() && Walk(0, 0, 0x1000)); /* before the child is awake */
  ModelWrite(M_USB, 0x20, 1);
  Pump(2000 * MS);
  EXPECT("L2 H1 ");

  Cable(0x10828200, 0);
  Pump(3000 * MS);
  EXPECT("G0 no-host r1 ");
  CHECK(!T.Child && !PhyPowered() && !Released());
  CHECK(i->Listen(i->Header.Context, NULL, NULL) == STATUS_SUCCESS);
  Cable(DOCK, 0x8573);
  Pump(3000 * MS);
  EXPECT("host ");
  Cable(0, 0);
  Pump(1000 * MS); /* nothing but the role wakes the worker */
  EXPECT("no-host ");
  CHECK(!PhyPowered() && !Released());
  i->Header.InterfaceDereference(i->Header.Context);
  Remove();
  CHECK(i->Listen(i->Header.Context, NULL, NULL) == STATUS_SUCCESS); /* no harm */
}

/* Attached at the start; the display switch is off; the display driver that
 * never answers does not hold up a sleep. */
static void Start2(void) {
  uint64_t before;

  Where = "attached at start";
  Boot();
  NtSwitch[2] = 0;
  Cable(DOCK, 0x8573);
  Start();
  CHECK(Interface()->Listen(&Own, Listener, &T) == STATUS_SUCCESS);
  Pump(3000 * MS);
  EXPECT("host ");
  CHECK(atcphy_get_mode(Own.Backend.Phy) == ATCPHY_MODE_USB3);
  Remove();

  Boot();
  Cable(DOCK, 0x8573);
  Start();
  CHECK(Interface()->Listen(&Own, Listener, &T) == STATUS_SUCCESS);
  Pump(3000 * MS);
  CHECK(Interface()->Acquire(&Own, T.Epoch, 0) == STATUS_SUCCESS);
  T.NoRelease = true;
  before = NtClock();
  Remove();
  CHECK(NtClock() - before < 1000 * MS);
}

/* The pin does not help: every second a look, and the port still works. */
static void NoPin(void) {
  uint32_t isrs, transfers, pin;

  Where = "no pin";
  Boot();
  M.Reg[M_PINS][104] = 3u << 1 | 0u << 16; /* another pin in the group */
  Start();
  CHECK(!Own.PinUsable);
  pin = M.Reg[M_PINS][106];
  Pump(5000 * MS);
  CHECK(T.GaveUp == 1 && !T.Connected); /* or it repeats for ever */
  Cable(DOCK, 0x8533);
  Pump(5000 * MS);
  EXPECT("host ");
  CHECK(M.Reg[M_PINS][106] == pin && T.Isrs == 0); /* never touched */
  Remove();

  Where = "foreign controller";
  Boot();
  Cable(0, 0);
  T.Foreign = true;
  Start();
  Pump(5000 * MS);
  isrs = T.Isrs;
  CHECK(isrs >= ATC_LINE_EMPTY_LIMIT && isrs < 2 * ATC_LINE_EMPTY_LIMIT);
  transfers = M.Transfers;
  Pump(10000 * MS);
  CHECK(T.Isrs == isrs && M.Transfers - transfers < 200);
  Cable(DOCK, 0x8533);
  Pump(5000 * MS);
  EXPECT("host ");
  Remove();

  Where = "line of others";
  Boot();
  Cable(0, 0);
  Start();
  Pump(1000 * MS);
  Nt.Irql = DIRQL;
  for (uint32_t i = 0; i < ATC_LINE_FOREIGN_LIMIT; i++)
    CHECK(!OwnIsr(&Own));
  Nt.Irql = 0;
  CHECK(Own.GiveUpDpc.Queued); /* on another processor */
  KeFlushQueuedDpcs();
  Pump(100 * MS);
  CHECK(T.GaveUp == 1 && (M.Reg[M_PINS][106] >> 1 & 7u) == 7u);
  Cable(DOCK, 0x8533);
  Pump(3000 * MS);
  EXPECT("host ");
  Remove();

  Where = "power events";
  Boot();
  Cable(0, 0);
  Start();
  for (uint32_t i = 0; i < 50; i++) {
    M.Data[0x14][1] |= 2; /* a charger negotiates */
    Pump(200 * MS);
  }
  CHECK(T.GaveUp == 0 && T.Connected && (M.Reg[M_PINS][106] >> 1 & 7u) == 3u);
  Remove();

  Where = "deaf controller";
  Boot();
  Cable(DOCK, 0x8533);
  T.Deaf = true;
  M.Silent = 1;
  Start();
  Pump(5000 * MS);
  EXPECT("");
  T.Deaf = false;
  M.Silent = 0;
  Pump(5000 * MS);
  EXPECT("host ");
  Remove();

  Where = "deaf later";
  Boot();
  Cable(0, 0);
  Start();
  Pump(1000 * MS);
  isrs = T.Isrs;
  T.Deaf = true;
  Cable(DOCK, 0x8533);
  Pump(20000 * MS);
  EXPECT("");
  /* Masked until a read succeeds. */
  CHECK(T.Isrs == isrs + 1 && (M.Reg[M_PINS][106] >> 1 & 7u) == 7u);
  T.Deaf = false;
  M.Silent = 0;
  Pump(5000 * MS);
  EXPECT("host ");
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 3u);
  Remove();
}

/* The interrupt comes while the worker is at any place of its work. */
static void Storm(void) {
  Where = "storm";
  Boot();
  Start();
  for (uint32_t i = 0; i < 3000; i++) {
    Cable(i % 3 ? DOCK : 0x10828200, i % 3 ? (i % 2 ? 0x8573 : 0x8553) : 0);
    Pump(i * 37 % 1900 * MS);
    T.Log[0] = 0;
  }
  Cable(DOCK, 0x8573);
  Pump(60000 * MS);
  CHECK(T.Child && Running() && Own.Port.Now.Mode == AxdPhyUsb3Dp2);
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 3u && Own.Port.Wait == AtcWaitNothing);
  Remove();
}

static void Speaks(void) { Cable(DOCK, 0x8573); }

/* Both ports on one pin and one bus: every order of start, stop, failure. */
static void Neighbours(void) {
  uint32_t random = 1;

  Where = "neighbours";
  Boot();
  Blob.P[0].Owner = AtcOwnerWindows;
  Sum(&Blob);
  Two = true;
  Swap(&Slot[0], true); /* the same start state */
  Slot[0].Data[0x1a][0] = 0;
  Start();
  Select(0);
  MakeResources();
  CHECK(AddDevice() == ATC_MODE_OWN);
  CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
  CHECK(Owns[0].LineIndex == Owns[1].LineIndex && Owns[0].BusIndex == Owns[1].BusIndex);
  CHECK(PowerUp() == STATUS_SUCCESS);

  /* Each one alone, then the other. */
  Cable(DOCK, 0x8533);
  Pump(3000 * MS);
  EXPECT("host ");
  OTHER(EXPECT(""));
  OTHER(Cable(DOCK, 0x8533));
  Pump(3000 * MS);
  OTHER(EXPECT("host "));
  EXPECT("");
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 3u);
  CHECK(NtWorkers[0].Until == 0 && NtWorkers[1].Until == 0);

  /* One goes away with an event of the other pending, and comes back. */
  for (uint32_t i = 0; i < 400; i++) {
    int device;

    random = random * 1103515245u + 12345u;
    device = random >> 16 & 1u;
    Select(device);
    T.Log[0] = 0;
    if (T.Connected && (random >> 18 & 3u) == 0) {
      OTHER(Cable(random >> 20 & 1u ? DOCK : 0x10828200, random >> 20 & 1u ? 0x8533 : 0));
      if (T.Child)
        ModelWrite(M_USB, 0x20, 0);
      if (random >> 21 & 1u) {
        T.Child = T.Coming = T.Leaving = false;
        RemoveDevice();
        CHECK(T.Mapped == 0);
      } else {
        PowerDown();
      }
    } else if (!T.Connected) {
      if (T.Mapped == 0) {
        MakeResources();
        CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
      }
      CHECK(PowerUp() == STATUS_SUCCESS);
      if (T.Child)
        ModelWrite(M_USB, 0x20, 1);
    } else {
      Cable(random >> 20 & 1u ? DOCK : 0x10828200, random >> 20 & 1u ? 0x8533 : 0);
    }
    OTHER(T.Log[0] = 0);
    Pump((random >> 22 & 255u) * 10 * MS);
  }
  for (int i = 0; i < 2; i++) {
    Select(i);
    if (T.Mapped == 0) {
      MakeResources();
      CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
    }
    if (!T.Connected) {
      CHECK(PowerUp() == STATUS_SUCCESS);
      if (T.Child)
        ModelWrite(M_USB, 0x20, 1);
    }
    Cable(DOCK, 0x8533);
  }
  Pump(60000 * MS);
  for (int i = 0; i < 2; i++) {
    Select(i);
    CHECK(T.Child && Running() && Own.Port.Wait == AtcWaitNothing);
    CHECK(NtWorker.Until == 0 && !AtcLinePoll(&G.Line[Own.LineIndex].State));
  }

  /* The controller of one speaks while its device goes to sleep: the other one
   * must not take that for a pin nobody explains. */
  Select(0);
  Ts[0].Log[0] = Ts[1].Log[0] = 0;
  CHECK(Interface()->Listen(&Own, Listener, &T) == STATUS_SUCCESS);
  Cable(DOCK, 0x8573);
  Pump(3000 * MS);
  CHECK(Interface()->Acquire(&Own, T.Epoch, 0) == STATUS_SUCCESS);
  T.SlowRelease = true;
  ModelWrite(M_USB, 0x20, 0);
  Between = Speaks;
  PowerDown();
  CHECK(Between == NULL && !G.Line[Own.LineIndex].State.Broken);
  Between = Speaks;
  CHECK(PowerUp() == STATUS_SUCCESS);
  ModelWrite(M_USB, 0x20, 1);
  Between = NULL;
  Pump(3000 * MS);
  CHECK(Interface()->Listen(&Own, NULL, NULL) == STATUS_SUCCESS);
  /* It does not wake up, and nobody calls its D0 exit. */
  ModelWrite(M_USB, 0x20, 0);
  PowerDown();
  ApbStuck = true;
  CHECK(PowerUp() == STATUS_DEVICE_HARDWARE_ERROR);
  ApbStuck = false;
  CHECK((M.Data[0x16][0] | M.Data[0x16][1]) == 0);
  Speaks();
  Pump(3000 * MS);
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 3u); /* waits for nobody */
  T.Child = T.Coming = T.Leaving = false;
  OwnRelease(&Own);
  CHECK(!G.Line[Own.LineIndex].State.Broken && Ts[0].GaveUp + Ts[1].GaveUp == 0);
  MakeResources();
  CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
  CHECK(PowerUp() == STATUS_SUCCESS);
  Cable(DOCK, 0x8533);
  Pump(5000 * MS);
  CHECK(T.Child);

  /* One does not answer: the other one is not held up for ever. */
  T.Deaf = true;
  Cable(0x10828200, 0);
  OTHER(Cable(0x10828200, 0));
  Pump(5000 * MS);
  OTHER(CHECK(!T.Child && !PhyPowered()));
  CHECK(T.Child);
  T.Deaf = false;
  M.Silent = 0;
  Pump(5000 * MS);
  CHECK(!T.Child && (M.Reg[M_PINS][106] >> 1 & 7u) == 3u);

  RemoveDevice();
  Select(!NtDevice);
  RemoveDevice();
  CHECK((M.Reg[M_PINS][106] >> 1 & 7u) == 7u);
  Two = false;
  NothingLeft(0);
}

static void Refused(void) {
  Where = "refused";
#define MODE(change, want)                                                     \
  do {                                                                         \
    Boot();                                                                    \
    change;                                                                    \
    CHECK(Add() == (want));                                                    \
    CHECK(Interface()->Listen(&Own, Listener, &T) ==                           \
          ((want) == ATC_MODE_OWN ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED));   \
    CHECK(Interface()->Acquire(&Own, 0, 0) == STATUS_DEVICE_NOT_READY);        \
    NothingLeft(0);                                                            \
  } while (0)
  MODE((void)0, ATC_MODE_OWN);
  MODE(NtTableSize = 0, ATC_MODE_FOLLOW);
  MODE(Blob.P[1].Port ^= 4, ATC_MODE_REFUSE);
  MODE(NtSwitch[0] = 0, ATC_MODE_REFUSE);
  MODE(NtSwitch[1] = 0, ATC_MODE_REFUSE);
  MODE((Blob.P[1].Owner = AtcOwnerHypervisor, Sum(&Blob)), ATC_MODE_FOLLOW);
  MODE(Nt.FailAt = 1, ATC_MODE_REFUSE);
#undef MODE
#define PREPARE(change)                                                        \
  do {                                                                         \
    Boot();                                                                    \
    CHECK(Add() == ATC_MODE_OWN);                                              \
    change;                                                                    \
    CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) ==                        \
          STATUS_DEVICE_CONFIGURATION_ERROR);                                  \
    OwnRelease(&Own);                                                          \
    NothingLeft(0);                                                            \
  } while (0)
  PREPARE(Resources.Count--);
  PREPARE(Resources.D[1].u.Memory.Length -= 0x4000);
  PREPARE(Resources.D[0] = Resources.D[1]);
  PREPARE(Resources.D[Resources.Count++] = Resources.D[0]);
  PREPARE(NtMemory[0].NumberOfBytes.QuadPart += 0x4000); /* not in the table */
#undef PREPARE
}

/* Each call that can fail fails once. */
static void Failures(void) {
  uint32_t calls;

  Where = "failures";
  Boot();
  CHECK(Add() == ATC_MODE_OWN);
  Nt.Calls = 0;
  CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
  calls = Nt.Calls;
  OwnRelease(&Own);
  NothingLeft(0);
  CHECK(calls > 15);
  for (uint32_t at = 1; at <= calls; at++) {
    Boot();
    CHECK(Add() == ATC_MODE_OWN);
    Nt.Calls = 0;
    Nt.FailAt = at;
    CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) < 0);
    OwnRelease(&Own);
    NothingLeft(0);
  }

  /* The controller does not stop: the device does not start. */
  Boot();
  CHECK(Add() == ATC_MODE_OWN);
  CHECK(OwnPrepare(&Own, (WDFCMRESLIST)&Resources) == STATUS_SUCCESS);
  M.StuckRun = true;
  M.Reg[M_USB][9] = 0;
  CHECK(PowerUp() == STATUS_DEVICE_HARDWARE_ERROR);
  M.Reg[M_USB][8] = 0;
  OwnRelease(&Own);
  NothingLeft(0);

  /* Awake again, but the PHY is dead and a child exists: the device fails, or
   * the child would read registers of a controller in reset. */
  Boot();
  Cable(DOCK, 0x8533);
  Start();
  Pump(3000 * MS);
  CHECK(T.Child);
  ModelWrite(M_USB, 0x20, 0);
  PowerDown();
  ApbStuck = true;
  CHECK(PowerUp() == STATUS_DEVICE_HARDWARE_ERROR);
  ApbStuck = false;
  T.Child = false;
  OwnRelease(&Own);
  NothingLeft(0);

  /* The USB controller does not halt before the sleep, then the power goes. */
  Boot();
  Cable(DOCK, 0x8533);
  Start();
  Pump(3000 * MS);
  M.StuckRun = true;
  M.Reg[M_USB][9] = 0;
  PowerDown();
  CHECK(Released());
  M.StuckRun = false;
  memset(M.Reg[M_USB], 0, sizeof(M.Reg[M_USB]));
  memset(M.Reg[M_PIPE], 0, sizeof(M.Reg[M_PIPE]));
  M.Reg[M_USB][0xc120 / 4] = 0x5533180au;
  M.Reg[M_USB][0] = 0x01000020u;
  M.Reg[M_USB][9] = 1;
  memset(Phy, 0, sizeof(Phy));
  memset(Dart, 0, sizeof(Dart));
  CHECK(PowerUp() == STATUS_SUCCESS);
  CHECK(Released() && T.Child);
  Remove();

  /* A DART that does not let go: its tables stay, everything else goes. */
  Boot();
  Start();
  Cable(DOCK, 0x8533);
  Pump(3000 * MS);
  ModelWrite(M_USB, 0x20, 0);
  DartLocked = true;
  PowerDown();
  DartLocked = false;
  OwnRelease(&Own);
  CHECK(Nt.Contiguous > 0);
  NothingLeft(Nt.Contiguous);
}

int main(int argc, char **argv) {
  (void)argv;
  NtTraceOn = argc > 1;
  Life();
  Start2();
  NoPin();
  Storm();
  Neighbours();
  Refused();
  Failures();
  printf("OK\n");
  return 0;
}
