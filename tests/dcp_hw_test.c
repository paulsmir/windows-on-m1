/* SPDX-License-Identifier: MIT */
/* Registers, page tables, direct backend and frame messages. */
#include "dcp_fake_hw.h"

static uint32_t AllocationsLeft = UINT32_MAX;

static uint64_t OsNow(void *context) {
  (void)context;
  return 1;
}
static bool OsAllocate(void *context, size_t size, DCP_MEMORY *memory) {
  MEM *m;

  (void)context;
  if (AllocationsLeft == 0)
    return false;
  AllocationsLeft--;
  m = AddMemory(NextPhysical, size, false);
  NextPhysical += size + 0x4000;
  memory->Cpu = m->Cpu;
  memory->Physical = m->Physical;
  memory->Size = size;
  return true;
}
static void OsFree(void *context, const DCP_MEMORY *memory) {
  MEM *m = FindMemory(memory->Physical, memory->Size);

  (void)context;
  CHECK(m != NULL && !m->Fixed && m->Cpu == memory->Cpu &&
        m->Size == memory->Size);
  CheckForgotten(memory->Physical, memory->Size);
  free(m->Cpu);
  memset(m, 0, sizeof(*m));
}
static uint8_t *OsReserved(void *context, uint64_t physical, uint64_t size) {
  MEM *m = FindMemory(physical, size);

  (void)context;
  return m != NULL && m->Fixed ? m->Cpu + (physical - m->Physical) : NULL;
}
static DCP_STATUS OsLink(void *context, const AXD_PHY_OP *op, uint32_t id) {
  (void)context;
  (void)op;
  (void)id;
  return DcpOk;
}
static void OsWait(void *context) { (void)context; }
static const DCP_OS_OPS Os = {OsNow,  OsNow,  OsAllocate, OsFree, OsReserved,
                              OsLink, OsWait, FakePulse};

static DCP_BACKEND B;

static void Start(void) {
  DCP_BACKEND_CONFIG config;

  BootFirmware();
  AllocationsLeft = UINT32_MAX;
  config = FakeConfig(&Os);
  CHECK(DcpBackendInit(&B, &config) == DcpOk);
  CHECK(Hw.Resets == 0 && Hw.Dart[0].Invalidations == 0);
}

static bool At(uint32_t which, uint32_t stream, uint64_t address,
               uint64_t physical, bool text) {
  uint64_t found;
  bool w;

  return Walk(which, stream, address, &found, &w) && found == physical &&
         w == text;
}

static bool Empty(uint32_t which, uint32_t stream, uint64_t address) {
  uint64_t found;
  bool w;

  return !Walk(which, stream, address, &found, &w);
}

static void TestResetCleansUp(void) {
  Start();
  /* An earlier owner: a page in the firmware's table, a table that is gone,
   * a wrong page inside the image's range. */
  PutEntry(TABLES + 0x8000, 700, 0x855550000ull | 3);
  PutEntry(TABLES, 0x88, FOREIGN | 1);
  PutEntry(TABLES + 0x4000, 1, 0x855554000ull | 3);
  Hw.CpuControl = 0x10; /* still running */
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(B.Removed == 3 && B.Added == 2 && Hw.Resets == 2);
  CHECK(!(Hw.CpuControl & 0x10) && Hw.Power);
  CHECK(At(0, 0, 0, IMAGE, true) && At(0, 0, 0x4000, IMAGE + 0x4000, true));
  CHECK(At(0, 0, 0x2000000, DATA, false));
  CHECK(At(0, 0, 0x2004000, DATA + 0x4000, false));
  CHECK(Empty(0, 0, 0x2000000 + 700 * 0x4000));
  CHECK(Empty(0, 0, 0x88ull << 25));
  /* Again: nothing left to do, one reset. */
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(B.Removed == 0 && B.Added == 0 && Hw.Resets == 3);
  /* Afterwards the display DART lets nothing through and points nowhere. */
  Hw.StuckAfter = 1;
  CHECK(DcpBackendFree(&B) == DcpInvalid && Allocated() >= 8);
  CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);
  for (uint32_t i = 0; i < 64; i++)
    CHECK(Hw.Dart[1].Ttbr[i] == 0 && Hw.Dart[1].Tcr[i / 4] == 0);
}

static void TestResetRefuses(void) {
  for (uint32_t i = 0; i < 9; i++) {
    static char where[16];

    snprintf(where, sizeof(where), "refuse %u", i);
    Where = where;
    Start();
    switch (i) {
    case 0:
      Hw.Power = false; /* no other register may be touched */
      break;
    case 1:
      Hw.ResetIgnored = true;
      break;
    case 2:
      Hw.CpuControl = 0x10;
      Hw.CpuKeepsRunning = true;
      break;
    case 3:
      Hw.Dart[0].Ttbr[0] = 0x80000000u | (uint32_t)(FOREIGN >> 12);
      break;
    case 4:
      Hw.Dart[0].Tcr[0] = 0x1100; /* bypass */
      break;
    case 5:
      Hw.Dart[0].Ttbr[0] = 0;
      break;
    case 6:
      Hw.StuckAfter = 1;
      break;
    case 7:
      Hw.Dart[1].Config = 1u << 15;
      break;
    default:
      Hw.StuckAfter = 3; /* after the image: display DART */
      break;
    }
    CHECK(DcpBackendOps.Reset(&B) == DcpInvalid);
    CHECK(B.Step == (i < 2    ? DcpResetPulse
                     : i == 2 ? DcpResetStopped
                              : DcpResetTables));
    CHECK(DcpBackendOps.StartCpu(&B) == DcpInvalid);
    if (i < 3) { /* no table was written: nothing can reach the memory */
      CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);
      continue;
    }
    CHECK(DcpBackendFree(&B) == DcpInvalid); /* the memory stays */
    CHECK(Allocated() >= 8);
  }
  Where = "";
}

static void TestMappings(void) {
  uint64_t a = 0, b = 0, c, p;
  uint64_t pages[4] = {0x820000000ull, 0x830004000ull, 0x820008000ull,
                       0x840000000ull};
  bool w;

  Start();
  Hw.Power = false; /* before the first reset: no register is touched */
  CHECK(DcpBackendMapFrame(&B, pages, 4, &c) == DcpBusy && c == 0);
  Hw.Power = true;
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(DcpBackendOps.Map(&B, DcpSpaceFirmware, 0x850000000ull, 0x8000, 0x4000,
                          &a) == DcpOk);
  CHECK((a & ADDRESS_BASE) == ADDRESS_BASE);
  CHECK(At(0, 0, a & ~ADDRESS_BASE, 0x850000000ull, false));
  CHECK(DcpBackendOps.Map(&B, DcpSpaceFirmware, 0x860000000ull, 0x100000,
                          0x10000, &b) == DcpOk);
  CHECK((b & 0xffff) == 0 && b != a);
  CHECK(Empty(0, 0, (b & ~ADDRESS_BASE) + 0x100000)); /* one page free */
  c = a; /* taken */
  CHECK(DcpBackendOps.Map(&B, DcpSpaceFirmware, 0x870000000ull, 0x4000, 0x4000,
                          &c) == DcpBusy);
  c = 0;
  CHECK(DcpBackendOps.Map(&B, DcpSpaceFirmware, 0x870000001ull, 0x4000, 0x4000,
                          &c) == DcpUnsupported); /* refused, all is well */

  /* Register DMA: the very same number, in its own stream. */
  c = a;
  CHECK(DcpBackendOps.Map(&B, DcpSpacePiodma, 0x850000000ull, 0x8000, 0x4000,
                          &c) == DcpOk);
  CHECK(c == a && At(1, 4, a, 0x850000000ull, false) && Empty(1, 0, a));
  CHECK(DcpBackendOps.Unmap(&B, DcpSpacePiodma, a, 0x8000) == DcpOk);
  CHECK(Empty(1, 4, a) && !Empty(0, 0, a & ~ADDRESS_BASE));

  /* A frame in pieces. */
  CHECK(DcpBackendMapFrame(&B, pages, 4, &c) == DcpOk && c != 0);
  for (uint32_t i = 0; i < 4; i++)
    CHECK(At(1, 0, c + i * 0x4000ull, pages[i], false));
  CHECK(Empty(1, 4, c));
  CHECK(DcpBackendUnmapFrame(&B, c, 4) == DcpOk && Empty(1, 0, c));
  pages[2] = 0x820008800ull;
  CHECK(DcpBackendMapFrame(&B, pages, 4, &c) == DcpInvalid && c == 0);
  CHECK(Empty(1, 0, 0x4000));

  CHECK(DcpBackendOps.Resolve(&B, 0x4000 | ADDRESS_BASE, 0x4000) ==
        FindMemory(IMAGE, 1)->Cpu + 0x4000);
  CHECK(DcpBackendOps.Resolve(&B, 0x4000, 0x4001) == NULL);
  CHECK(DcpBackendOps.Resolve(&B, a, 0x1000) == NULL);

  /* Not confirmed: the answer says so, and stays so until a clean reset. */
  Hw.StuckAfter = 1;
  CHECK(DcpBackendOps.Unmap(&B, DcpSpaceFirmware, a, 0x8000) == DcpInvalid);
  CHECK(B.Firmware.Stale);
  CHECK(DcpBackendOps.Reset(&B) == DcpOk && !B.Firmware.Stale);
  CHECK(Empty(0, 0, b & ~ADDRESS_BASE)); /* the reset removed it */
  CHECK(!Walk(1, 0, 0x4000, &p, &w));
  CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);
}

/* The whole picture memory, once: the display can look, not write, and what it
 * sees can be taken away without a fault. */
static void CheckRange(uint64_t physical, bool black) {
  uint64_t p;
  bool text;

  for (uint64_t at = 0; at < B.Range.Size; at += 0x4000) {
    CHECK(Walk(1, 0, B.Range.Address + at, &p, &text) && !text && WalkNoWrite);
    CHECK(p == (black ? physical : physical + at));
  }
  CHECK(Empty(1, 4, B.Range.Address));
  CHECK(Empty(1, 0, B.Range.Address + B.Range.Size));
}

static bool AlwaysStuck(void) { return true; }

static void TestReadOnlyRange(void) {
  const uint64_t base = 0x840000000ull, size = 0x18000000ull; /* 384 MiB */
  DCP_DART_FORMAT old = DcpDartT8020;
  uint64_t b = 0, c, p, page = 0x900000000ull, a, black;
  size_t before;
  bool text;

  Start();
  CHECK(DcpBackendMapRange(&B, base, size) == DcpBusy);
  CHECK(DcpBackendHideRange(&B) == DcpEmpty);
  CHECK(DcpBackendShowRange(&B) == DcpEmpty);
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  before = Allocated();
  CHECK(DcpBackendMapRange(&B, base + 1, 0x4000) == DcpInvalid);
  CHECK(DcpBackendMapRange(&B, base, 0) != DcpOk);
  CHECK(DcpBackendMapRange(&B, 0xffffffff0000ull, 0x4000) == DcpInvalid);
  CHECK(B.Range.Size == 0 && Empty(1, 0, 0x4000));

  AllocationsLeft = 0;
  CHECK(DcpBackendMapRange(&B, base, size) == DcpFull && B.Range.Size == 0);
  AllocationsLeft = 5; /* some of the tables only */
  CHECK(DcpBackendMapRange(&B, base, size) != DcpOk && B.Range.Size == 0);
  AllocationsLeft = UINT32_MAX;
  CHECK(Allocated() >= before);

  CHECK(DcpBackendMapRange(&B, base, size) == DcpOk && !B.Range.Shown);
  CHECK(B.Range.ReadOnly);
  CHECK(DcpBackendMapRange(&B, base, size) == DcpBusy);
  a = B.Range.Address;
  black = B.Range.Black.Physical;
  CHECK(a != 0 && FindMemory(black, 0x4000) != NULL);
  CheckRange(black, true);
  CHECK(DcpBackendShowRange(&B) == DcpOk && B.Range.Shown);
  CheckRange(base, false);
  CHECK(DcpDartIsReadOnly(&B.Frames, a, size));
  /* One writable page in it is seen, and so is a hole. */
  CHECK(DcpDartUnmap(&B.Frames, a + 0x4000, 0x4000) == DcpOk);
  CHECK(!DcpDartIsReadOnly(&B.Frames, a, size));
  CHECK(DcpDartMap(&B.Frames, a + 0x4000, base + 0x4000, 0x4000, false) ==
        DcpOk);
  CHECK(!DcpDartIsReadOnly(&B.Frames, a, size));
  /* A single picture is mapped as before. */
  CHECK(DcpBackendMapFrame(&B, &page, 1, &b) == DcpOk);
  CHECK(Walk(1, 0, b, &p, &text) && !WalkNoWrite);
  CHECK(DcpBackendUnmapFrame(&B, b, 1) == DcpOk);
  CHECK(DcpBackendHideRange(&B) == DcpOk && !B.Range.Shown);
  CheckRange(black, true);
  CheckForgotten(base, size); /* also what the DART remembered */
  /* A reset does not bring it back. */
  CHECK(DcpBackendShowRange(&B) == DcpOk);
  CHECK(DcpBackendHideRange(&B) == DcpOk);
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CheckRange(black, true);
  CHECK(DcpDartPoint(&B.Frames, a + size, base, 0x2000000, false) ==
        DcpInvalid); /* no table there */

  /* Not confirmed: not hidden.  The second try or a reset settles it. */
  CHECK(DcpBackendShowRange(&B) == DcpOk);
  Hw.StuckAfter = 1;
  CHECK(DcpBackendHideRange(&B) != DcpOk && B.Range.Shown);
  CHECK(DcpBackendHideRange(&B) == DcpOk && !B.Range.Shown);
  CheckForgotten(base, size);
  CHECK(DcpBackendShowRange(&B) == DcpOk);
  Hw.StuckAfter = 1;
  CHECK(DcpBackendHideRange(&B) != DcpOk);
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(DcpBackendHideRange(&B) == DcpOk && !B.Range.Shown);

  /* Without power, and with power until the next reset, the DART is left alone:
   * a register access without power fails the test. */
  CHECK(DcpBackendMapFrame(&B, &page, 1, &b) == DcpOk);
  c = b;
  DcpBackendPowerOff(&B);
  for (uint32_t i = 0; i < 2; i++) {
    Hw.Power = i != 0;
    CHECK(DcpBackendUnmapFrame(&B, c, 1) == DcpBusy);
    CHECK(DcpBackendMapFrame(&B, &page, 1, &b) == DcpBusy && b == 0);
    CHECK(DcpBackendHideRange(&B) == DcpBusy);
    CHECK(DcpBackendShowRange(&B) == DcpBusy && !B.Range.Shown);
    CHECK(DcpBackendMapRange(&B, base, size) == DcpBusy);
    CHECK(DcpBackendFree(&B) == DcpInvalid);
    DcpBackendSilence(&B);
  }
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(DcpBackendUnmapFrame(&B, c, 1) == DcpOk);
  CHECK(DcpBackendHideRange(&B) == DcpOk);
  CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);

  /* A type without the bit works too, and says so. */
  old.NoWriteBits = 0;
  Start();
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  B.Frames.Format = &old;
  CHECK(DcpBackendMapRange(&B, base, 0x8000) == DcpOk && !B.Range.ReadOnly);
  CHECK(DcpBackendShowRange(&B) == DcpOk);
  CHECK(Walk(1, 0, B.Range.Address, &p, &text) && p == base && !WalkNoWrite);
  CHECK(DcpBackendHideRange(&B) == DcpOk);
  CheckForgotten(base, 0x8000);
  CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);

  /* A confirmation of the first attempt may be missing: until it works it does
   * not count as hidden, and after a reset it can be made again. */
  for (uint32_t at = 1; at <= 3; at++) {
    Start();
    CHECK(DcpBackendOps.Reset(&B) == DcpOk);
    Hw.StuckAfter = at == 3 ? 0 : at;
    FakeStuck = at == 3 ? AlwaysStuck : NULL;
    CHECK(DcpBackendMapRange(&B, base, 0x8000) != DcpOk);
    CHECK(B.Range.Size != 0 && !B.Range.Ready && (B.Range.Shown || at == 1));
    CHECK(DcpBackendShowRange(&B) != DcpOk);
    if (at == 3)
      CHECK(DcpBackendMapRange(&B, base, 0x8000) != DcpOk && B.Range.Shown);
    FakeStuck = NULL;
    CHECK(DcpBackendOps.Reset(&B) == DcpOk);
    CHECK(DcpBackendMapRange(&B, base, 0x8000) == DcpOk && !B.Range.Shown);
    CHECK(DcpBackendMapRange(&B, base, 0x8000) == DcpBusy);
    CheckForgotten(base, 0x8000);
    CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);
  }

  /* Not even at the end: tables and black page stay. */
  Start();
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(DcpBackendMapRange(&B, base, 0x8000) == DcpOk);
  black = B.Range.Black.Physical;
  Hw.StuckAfter = 1;
  CHECK(DcpBackendShowRange(&B) != DcpOk && B.Range.Shown);
  CHECK(DcpBackendFree(&B) != DcpOk && FindMemory(black, 0x4000) != NULL);
}

static void TestFaults(void) {
  DCP_DART_FAULT f;

  Start();
  CHECK(!DcpHwTakeFault(B.Config.Io, DcpBlockDisplayDart, &f));
  Hw.Dart[1].Error = 1u << 31 | 4u << 24 | 1u << 2;
  Hw.Dart[1].ErrorAddress = 0x3412345678ull;
  CHECK(!DcpHwTakeFault(B.Config.Io, DcpBlockFirmwareDart, &f));
  CHECK(DcpHwTakeFault(B.Config.Io, DcpBlockDisplayDart, &f));
  CHECK(f.Stream == 4 && f.Address == 0x3412345678ull && (f.Status & 4u));
  CHECK(!DcpHwTakeFault(B.Config.Io, DcpBlockDisplayDart, &f));
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(DcpBackendOps.StartCpu(&B) == DcpOk && DcpHwCpuRuns(B.Config.Io));
  DcpHwHaltCpu(B.Config.Io);
  CHECK(!DcpHwCpuRuns(B.Config.Io));
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);
}

/* Random work against a plain array as reference. */
static void TestTablesRandomly(void) {
  enum { Slots = 64 };
  static struct {
    uint64_t Address, Physical;
    uint32_t Pages;
  } slot[Slots];
  uint32_t seed = 1, round, live = 0, full = 0;

  Start();
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  B.Frames.End = 0x6000000; /* 96 MiB: three tables, soon full */
  memset(slot, 0, sizeof(slot));
  for (round = 0; round < 20000; round++) {
    uint32_t i;

    seed = seed * 1103515245u + 12345u;
    i = seed >> 16 & (Slots - 1);
    if (slot[i].Pages != 0) {
      CHECK(DcpDartUnmap(&B.Frames, slot[i].Address,
                         slot[i].Pages * 0x4000ull) == DcpOk);
      slot[i].Pages = 0;
      live--;
    } else {
      uint32_t pages = 1 + (seed >> 22) % 300;
      uint64_t physical = 0x900000000ull + (uint64_t)(seed >> 8) * 0x4000;
      DCP_STATUS status = DcpDartFind(&B.Frames, pages * 0x4000ull, 0x4000,
                                      &slot[i].Address);

      if (status == DcpFull) {
        full++;
        continue;
      }
      CHECK(status == DcpOk && slot[i].Address >= 0x4000 &&
            slot[i].Address + pages * 0x4000ull <= B.Frames.End);
      CHECK(DcpDartMap(&B.Frames, slot[i].Address, physical, pages * 0x4000ull,
                       false) == DcpOk);
      slot[i].Physical = physical;
      slot[i].Pages = pages;
      live++;
    }
    if (round % 64 == 0)
      for (i = 0; i < Slots; i++)
        if (slot[i].Pages != 0) {
          uint64_t last = (slot[i].Pages - 1) * 0x4000ull;

          CHECK(At(1, 0, slot[i].Address, slot[i].Physical, false));
          CHECK(At(1, 0, slot[i].Address + last, slot[i].Physical + last,
                   false));
          CHECK(Empty(1, 0, slot[i].Address + last + 0x4000));
        }
  }
  CHECK(live > 10 && full > 100 && B.Frames.TableCount <= 4);
  CHECK(DcpBackendFree(&B) == DcpOk && Allocated() == 0);
}

static void TestNoMemory(void) {
  DCP_BACKEND_CONFIG config;
  uint64_t a = 0;
  uint32_t i;

  for (i = 0; i < 8; i++) {
    BootFirmware();
    config = FakeConfig(&Os);
    AllocationsLeft = i;
    CHECK(DcpBackendInit(&B, &config) == DcpFull && Allocated() == 0);
  }
  Start();
  CHECK(DcpBackendOps.Reset(&B) == DcpOk);
  AllocationsLeft = 0;
  CHECK(DcpBackendOps.Map(&B, DcpSpaceFirmware, 0x850000000ull, 0x4000, 0x4000,
                          &a) == DcpFull);
  AllocationsLeft = UINT32_MAX;
  CHECK(DcpBackendOps.Map(&B, DcpSpaceFirmware, 0x850000000ull, 0x4000, 0x4000,
                          &a) == DcpOk);
}

static void TestConfig(void) {
  for (uint32_t i = 0; i < 11; i++) {
    DCP_BACKEND_CONFIG c;

    BootFirmware();
    c = FakeConfig(&Os);
    switch (i) {
    case 0: c.TableEnd = c.TableStart; break;
    case 1: c.SegmentCount = 0; break;
    case 2: c.SegmentCount = 9; break;
    case 3: c.Segments[1].Address = c.FirmwareFirst; break;
    case 4: c.Segments[0].Size = 0x1000; break;
    case 5: c.RegisterCount = 6; break;
    case 6: c.Registers[3].Physical += 0x100; break;
    case 7: c.FirmwareEnd |= ADDRESS_BASE; break;
    case 8: c.FrameFirst = 0; break;
    case 9: c.Registers[6].Size = 0; break;
    default: c.FrameEnd += 1; break;
    }
    CHECK(DcpBackendInit(&B, &c) == DcpInvalid && Allocated() == 0);
  }
}

/* ---- frames --------------------------------------------------------------- */

static DCP_LAYER Layer(uint64_t address, uint32_t w, uint32_t h, DCP_RECT to) {
  DCP_LAYER l;

  memset(&l, 0, sizeof(l));
  l.Address = address;
  l.Format = DCP_FORMAT_BGRA8;
  l.Width = w;
  l.Height = h;
  l.Stride = (w * 4 + 63) & ~63u;
  l.Source = (DCP_RECT){0, 0, w, h};
  l.Target = to;
  return l;
}

static void TestFrameRules(void) {
  static const DCP_PIPE_LIMITS limits = {2, 32, 4, 2};
  const DCP_RECT all = {0, 0, 2560, 1600};
  struct {
    const char *Name;
    DCP_STATUS Want;
    DCP_LAYER Layer;
  } t[] = {
      {"whole", DcpOk, Layer(1, 2560, 1600, all)},
      {"4 times up", DcpOk, Layer(1, 640, 400, all)},
      {"over 4 times up", DcpInvalid, Layer(1, 639, 400, all)},
      {"half", DcpOk, Layer(1, 5120, 3200, all)},
      {"under half", DcpInvalid, Layer(1, 5121, 3200, all)},
      {"smallest", DcpOk, Layer(1, 32, 32, (DCP_RECT){2528, 1568, 32, 32})},
      {"too small", DcpInvalid, Layer(1, 31, 32, (DCP_RECT){0, 0, 31, 32})},
      {"over the edge", DcpInvalid, Layer(1, 64, 64, (DCP_RECT){2497, 0, 64, 64})},
      {"wrap", DcpInvalid, Layer(1, 64, 64, (DCP_RECT){0xffffffe0u, 0, 64, 64})},
      {"nothing", DcpInvalid, Layer(0, 64, 64, all)},
      {"stride", DcpInvalid, Layer(1, 64, 64, (DCP_RECT){0, 0, 64, 64})},
      {"format", DcpUnsupported, Layer(1, 64, 64, (DCP_RECT){0, 0, 64, 64})},
      {"source outside", DcpInvalid, Layer(1, 64, 64, (DCP_RECT){0, 0, 64, 64})},
  };

  t[10].Layer.Stride = 64 * 4 - 64;
  t[11].Layer.Format = 0x12345678;
  t[12].Layer.Source.X = 1;
  for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
    DCP_FRAME frame;

    Where = t[i].Name;
    memset(&frame, 0, sizeof(frame));
    frame.Layers[0] = t[i].Layer;
    CHECK(DcpCheckFrame(&frame, &limits, 2560, 1600) == t[i].Want);
    frame.Layers[1] = t[i].Layer;
    frame.Layers[0].Address = 0; /* a frame without the lower layer */
    CHECK(DcpCheckFrame(&frame, &limits, 2560, 1600) == t[i].Want);
    frame.Layers[2] = Layer(1, 2560, 1600, all); /* a layer that is not there */
    CHECK(DcpCheckFrame(&frame, &limits, 2560, 1600) != DcpOk);
  }
  Where = "";
}

/* Our message for the same picture as the reference; written to a file. */
static void WriteSwaps(const char *path) {
  static const DCP_SWAP_STYLE panel = {
      .Flags1 = 0x861202,
      .Flags2 = 4,
      .ColorSpace = 1,
      .Transfer = 13,
      .PixelSize = 4,
      .Panel = true,
      .Backlight = 0x58f058d0,
  };
  const DCP_RECT all = {0, 0, 2560, 1600}, box = {100, 200, 640, 480};
  static uint8_t out[0x1884];
  FILE *f = fopen(path, "wb");

  CHECK(f != NULL);
  for (uint32_t i = 0; i < 8; i++) { /* then the same for this pipe */
    const DCP_SWAP_STYLE *style =
        i < 4 ? &panel : &DcpPipeT8103External.Style;
    uint32_t picture = i % 4;
    DCP_FRAME frame;

    memset(&frame, 0, sizeof(frame));
    frame.Layers[0] = Layer(0x12340000, 2560, 1600, all);
    if (picture == 1) /* scaled, with a border */
      frame.Layers[0] = Layer(0x12340000, 1920, 1080, (DCP_RECT){0, 80, 2560, 1440});
    if (picture >= 2) {
      frame.Layers[1] = Layer(0x56780000, 640, 480, box);
      frame.Layers[1].Premultiplied = true;
      frame.Layers[1].Format = DCP_FORMAT_RGBA8;
    }
    DcpBuildSwap(&DcpSwapLayout13_5, style, &frame, 2, 2560, 1600, picture == 3,
                 77 + picture, out);
    CHECK(fwrite(out, 1, sizeof(out), f) == sizeof(out));
  }
  fclose(f);
}

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  TestResetCleansUp();
  TestResetRefuses();
  TestMappings();
  TestReadOnlyRange();
  TestFaults();
  TestTablesRandomly();
  TestNoMemory();
  TestConfig();
  TestFrameRules();
  WriteSwaps(argv[1]);
  BootFirmware();
  for (size_t i = 0; i < MEMS; i++)
    free(Mem[i].Cpu);
  printf("OK\n");
  return 0;
}
