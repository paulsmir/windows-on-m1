/* SPDX-License-Identifier: MIT */
/* See display_ext_machine.h.  -DTHIS_MACHINE=Machine0 -DBOOT_BASE=... */
#define ON_REGISTERS
#define main static __attribute__((unused)) DcpModelMain
#include "dcp_backend.h"
#include "dcp_core.h"
/* The model's own variables become pointers to the driver's. */
#define Backend (*TheBackend)
#define Core (*TheCore)
#include "dcp_model_test.c"
#undef main

#include "display_ext_machine.h"

_Static_assert((int)MachineDrop == (int)FaultDrop &&
                   (int)MachineCrash == (int)FaultCrash &&
                   (int)MachineLink == (int)FaultLink &&
                   (int)MachineUnplug == (int)FaultUnplug &&
                   (int)MachineRefuseSubmit == (int)FaultRefuseSubmit &&
                   (int)MachineAbort == (int)FaultAbort,
               "names of the model");

static struct {
  uint64_t Ghost[9]; /* the scan-out may go on after the coprocessor stops */
  uint32_t Ghosts;
  uint32_t ResetsBad, Stuck;
  bool Ram[MEMS];
  uint64_t Left[MACHINE_READS]; /* still read when the driver let go of it */
  uint32_t LeftCount;
  bool Leaving; /* the driver has switched the tables off and frees them */
} X;

static bool XStuck(void) {
  if (X.Stuck == 0)
    return StuckFault();
  X.Stuck--;
  return true;
}
static bool XIgnores(void) {
  if (X.ResetsBad == 0)
    return ResetFault();
  X.ResetsBad--;
  return true;
}
static void Ghosts(void) {
  if (M.Scanout != 0)
    X.Ghost[X.Ghosts++] = M.Scanout;
  for (uint32_t i = 0; i < M.SwapCount; i++)
    X.Ghost[X.Ghosts++] = M.Swap[i].Address;
}
static void XHalt(void) {
  X.Ghosts = 0;
  Ghosts();
  Running = false;
}
static void XReset(void) {
  if (Running) {
    X.Ghosts = 0; /* else they are known since it was halted */
    Ghosts();
  }
  PowerCycleWithMail();
}

static void XLoad(char **files) {
  Timings = Load(files[0], &TimingsSize);
  Attributes = Load(files[1], &AttributesSize);
  EdidData = Load(files[2], &EdidSize);
  LinkService = Load(files[3], &LinkSize);
  AvService = Load(files[4], &AvSize);
}
static void XBoot(void) {
  for (size_t i = 0; i < MEMS; i++) {
    CHECK(!X.Ram[i]);
  }
  BootFirmware();
  PowerCycle();
  OldMail = 0;
  memset(&F, 0, sizeof(F));
  memset(&X, 0, sizeof(X));
  TheBackend = NULL;
  TheCore = NULL;
  FakeFull = ModelFull;
  FakePut = ModelPut;
  FakePeek = ModelPeek;
  FakeReset = XReset;
  FakeRun = ModelRun;
  FakeHalt = XHalt;
  FakeStuck = XStuck;
  FakeIgnoreReset = XIgnores;
}
static uint32_t XReads(uint64_t *found);
static void XAttach(void *backend, void *core) {
  if (backend == NULL && TheBackend != NULL) {
    X.Leaving = !Running;
    X.LeftCount = XReads(X.Left);
    X.Ghosts = 0;
  }
  X.Leaving = false;
  TheBackend = backend;
  TheCore = core;
}
static void XLeave(void) { X.Leaving = !Running; }
static void XSetClock(uint64_t now) { Clock = now; }
static uint32_t XRead32(uint32_t block, uint32_t at) {
  return FakeRead32(NULL, (DCP_BLOCK_KIND)block, at);
}
static void XWrite32(uint32_t block, uint32_t at, uint32_t value) {
  FakeWrite32(NULL, (DCP_BLOCK_KIND)block, at, value);
}
static uint64_t XRead64(uint32_t block, uint32_t at) {
  return FakeRead64(NULL, (DCP_BLOCK_KIND)block, at);
}
static void XWrite64(uint32_t block, uint32_t at, uint64_t value) {
  FakeWrite64(NULL, (DCP_BLOCK_KIND)block, at, value);
}
static int XPulse(void) { return FakePulse(NULL); }

static void XAddRam(uint8_t *cpu, uint64_t physical, size_t size) {
  for (size_t i = 0; i < MEMS; i++)
    if (Mem[i].Cpu == NULL) {
      Mem[i] = (MEM){cpu, physical, size, false};
      X.Ram[i] = true;
      return;
    }
  CHECK(false && "too many buffers");
}
static void XRemoveRam(uint64_t physical) {
  for (size_t i = 0; i < MEMS; i++)
    if (X.Ram[i] && Mem[i].Physical == physical) {
      if (TheBackend != NULL) {
        CHECK(Leads(&Backend.Firmware, physical, Mem[i].Size) == 0);
        CHECK(Leads(&Backend.Piodma, physical, Mem[i].Size) == 0);
      }
      CheckForgotten(physical, Mem[i].Size);
      memset(&Mem[i], 0, sizeof(Mem[i]));
      X.Ram[i] = false;
      return;
    }
  CHECK(false && "not given");
}
static uint8_t *XReserved(uint64_t physical, uint64_t size) {
  MEM *memory = FindMemory(physical, size);

  return memory != NULL && memory->Fixed
             ? memory->Cpu + (physical - memory->Physical)
             : NULL;
}
static void XPort(uint32_t port) { CablePort = port; }
static int XStep(void) { return ModelStep(); }
static int XLine(void) {
  return HostHead != HostTail || OldMail != 0 || (Running && F.Flood);
}
static uint64_t XNext(void) {
  uint64_t next = 0;

  if (!Running || M.Dead)
    return 0;
  if (SwapReady())
    next = M.Swap[0].Due;
  if (M.LateDue != 0 && (next == 0 || M.LateDue < next))
    next = M.LateDue;
  if (M.Deep == 3 && (next == 0 || M.DeepDue < next))
    next = M.DeepDue;
  return next;
}

static uint32_t XReads(uint64_t *found) {
  uint64_t address[MACHINE_READS];
  uint32_t n = 0, count = 0;

  if (TheBackend == NULL) {
    memcpy(found, X.Left, X.LeftCount * sizeof(found[0]));
    return X.LeftCount;
  }
  if (Running && M.SwapsDone != 0)
    X.Ghosts = 0; /* the first swap after the start, also a black one */
  if (Running) {
    address[n++] = M.Scanout;
    for (uint32_t i = 0; i < M.SwapCount; i++)
      address[n++] = M.Swap[i].Address;
  }
  for (uint32_t i = 0; i < X.Ghosts; i++)
    address[n++] = X.Ghost[i];
  for (uint32_t i = 0; i < n; i++) {
    uint64_t physical;
    bool text;

    if (address[i] == 0)
      continue;
    CHECK(TheBackend != NULL);
    if (!Walk(1, 0, address[i], &physical, &text)) {
      CHECK(X.Leaving);
      continue;
    }
    CHECK(WalkNoWrite);
    /* Not confirmed: the DART may still know the way to the picture. */
    if (Backend.Range.Shown)
      physical = Backend.Range.Physical + (address[i] - Backend.Range.Address);
    if (FindMemory(physical, 1) == NULL) /* else the black page */
      found[count++] = physical;
  }
  return count;
}
static int XRunning(void) { return Running; }
static int XShowing(void) { return Running && M.Scanout != 0; }
static uint32_t XResets(void) { return Hw.Resets; }
static void XFault(uint32_t kind, uint32_t at) {
  memset(&F, 0, sizeof(F));
  F.Kind = (FAULT)kind;
  F.At = at;
}
static int XHit(void) { return F.Hit; }
static void XBroken(uint32_t resets, uint32_t stuck) {
  X.ResetsBad = resets;
  X.Stuck = stuck;
}
static void XChatter(void) { OldMail = 1; }
static void XAgain(void) {
  if (Running)
    QueueProperty("TimingElements", TimingsSize);
}
static void XSilent(int silent) { F.SendShut = silent != 0; }

const MACHINE THIS_MACHINE = {
    BOOT_BASE, XLoad,      XBoot,    XAttach, XLeave, XSetClock, XRead32, XWrite32,
    XRead64,   XWrite64,   XPulse,   XAddRam, XRemoveRam, XReserved, XPort, XStep,
    XLine,     XNext,      XReads,   XRunning, XShowing, XResets, XFault,
    XHit,      XBroken,    XSilent,  XChatter, XAgain,
};
