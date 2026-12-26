/* SPDX-License-Identifier: MIT */
/*
 * Physical memory and the registers around a DCP, for the host tests: mailbox,
 * CPU control, reset and two DARTs that walk real page tables.
 */
#ifndef DCP_FAKE_HW_H
#define DCP_FAKE_HW_H

#include "dcp_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Not every test uses everything here. */
#pragma clang diagnostic ignored "-Wunused-function"

static const char *Where = "";
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s  [%s]\n", __FILE__, __LINE__, #x, Where);     \
      abort();                                                                 \
    }                                                                          \
  } while (0)

/* ---- physical memory ------------------------------------------------------ */

typedef struct MEM {
  uint8_t *Cpu;
  uint64_t Physical;
  size_t Size;
  bool Fixed; /* reserved by the boot firmware */
} MEM;

#define MEMS 512u
static MEM Mem[MEMS];
static uint64_t NextPhysical = 0x810000000ull;

static MEM *FindMemory(uint64_t physical, uint64_t size) {
  for (size_t i = 0; i < MEMS; i++)
    if (Mem[i].Cpu && physical >= Mem[i].Physical &&
        physical + size <= Mem[i].Physical + Mem[i].Size)
      return &Mem[i];
  return NULL;
}

static MEM *AddMemory(uint64_t physical, size_t size, bool fixed) {
  for (size_t i = 0; i < MEMS; i++)
    if (Mem[i].Cpu == NULL) {
      Mem[i].Cpu = calloc(1, size);
      CHECK(Mem[i].Cpu != NULL);
      Mem[i].Size = size;
      Mem[i].Physical = physical;
      Mem[i].Fixed = fixed;
      return &Mem[i];
    }
  CHECK(false && "too many buffers");
  return NULL;
}

static size_t Allocated(void) {
  size_t n = 0;
  for (size_t i = 0; i < MEMS; i++)
    n += Mem[i].Cpu != NULL && !Mem[i].Fixed;
  return n;
}

/* ---- registers ------------------------------------------------------------ */

#define TLB 262144u
typedef struct FAKE_DART {
  uint32_t Streams, Enabled, Config, Command;
  uint32_t Tcr[16], Ttbr[64];
  uint32_t Invalidations;
  uint32_t Error; /* status word of a fault */
  uint64_t ErrorAddress;
  /* What it may still remember: pages it could read since the last finished
   * invalidation of the stream. */
  struct {
    uint32_t Stream;
    uint64_t Physical;
  } Tlb[TLB];
  uint32_t TlbCount;
} FAKE_DART;

static struct {
  bool Power;
  uint32_t CpuControl;
  uint32_t Resets, Delays;
  FAKE_DART Dart[2]; /* coprocessor, display */
  uint64_t Mail;
  bool Room;
  /* Faults. */
  bool ResetIgnored, CpuKeepsRunning;
  uint32_t StuckAfter; /* the n-th invalidation from now never ends */
} Hw;

/* The other end of the mailbox. */
static bool (*FakeFull)(void);
static void (*FakePut)(uint8_t endpoint, uint64_t message);
static bool (*FakePeek)(uint8_t *endpoint, uint64_t *message, bool take);
static void (*FakeReset)(void);
static void (*FakeRun)(void);
static void (*FakeHalt)(void);
/* Faults by count, for the sweeps. */
static bool (*FakeStuck)(void);
static bool (*FakeIgnoreReset)(void);

static FAKE_DART *DartOf(DCP_BLOCK_KIND block) {
  CHECK(block == DcpBlockFirmwareDart || block == DcpBlockDisplayDart);
  return &Hw.Dart[block == DcpBlockDisplayDart];
}

/* Reads ahead everything that the stream can reach. */
static void FillTlb(FAKE_DART *dart, uint32_t stream) {
  if (!(dart->Enabled >> stream & 1) || dart->Tcr[stream] != 0x80)
    return;
  for (uint32_t r = 0; r < 4; r++) {
    uint32_t root = dart->Ttbr[stream * 4 + r];
    const MEM *first = FindMemory((uint64_t)(root & 0x7fffffff) << 12, 0x4000);

    for (uint32_t i = 0; root >> 31 && first && i < 2048; i++) {
      uint64_t entry = DcpGet64(first->Cpu +
                                (((uint64_t)(root & 0x7fffffff) << 12) -
                                 first->Physical) + i * 8);
      uint64_t at = entry & 0xffffffc000ull;
      const MEM *second = entry & 1 ? FindMemory(at, 0x4000) : NULL;

      for (uint32_t j = 0; second && j < 2048; j++) {
        uint64_t leaf = DcpGet64(second->Cpu + (at - second->Physical) + j * 8);

        if (!(leaf & 1))
          continue;
        CHECK(dart->TlbCount < TLB);
        dart->Tlb[dart->TlbCount].Stream = stream;
        dart->Tlb[dart->TlbCount++].Physical = leaf & 0xffffffc000ull;
      }
    }
  }
}

static void Invalidated(FAKE_DART *dart, bool finished) {
  uint32_t i, kept = 0;

  if (finished) {
    for (i = 0; i < dart->TlbCount; i++)
      if (!(dart->Streams >> dart->Tlb[i].Stream & 1))
        dart->Tlb[kept++] = dart->Tlb[i];
    dart->TlbCount = kept;
  }
  for (i = 0; i < 16; i++)
    if (dart->Streams >> i & 1)
      FillTlb(dart, i);
}

/* Memory that a device may still reach must not be given back. */
static void CheckForgotten(uint64_t physical, uint64_t size) {
  for (uint32_t d = 0; d < 2; d++)
    for (uint32_t i = 0; i < Hw.Dart[d].TlbCount; i++)
      CHECK(Hw.Dart[d].Tlb[i].Physical < physical ||
            Hw.Dart[d].Tlb[i].Physical >= physical + size);
}

static uint32_t FakeRead32(void *context, DCP_BLOCK_KIND block, uint32_t at) {
  uint8_t endpoint;
  uint64_t message;

  (void)context;
  CHECK(Hw.Power); /* else the read would fault */
  if (block == DcpBlockCpu) {
    switch (at) {
    case 0x44:
      return Hw.CpuControl;
    case 0x8110:
      Hw.Room = !(FakeFull && FakeFull());
      return Hw.Room ? 0 : 1u << 16;
    case 0x8114:
      return FakePeek && FakePeek(&endpoint, &message, false) ? 0 : 1u << 17;
    default:
      CHECK(false && "unknown register");
    }
  }
  if (at == 0xfc)
    return DartOf(block)->Enabled;
  if (at == 0x20)
    return DartOf(block)->Command;
  if (at == 0x60)
    return DartOf(block)->Config;
  if (at == 0x40)
    return DartOf(block)->Error;
  if (at == 0x50)
    return (uint32_t)DartOf(block)->ErrorAddress;
  if (at == 0x54)
    return (uint32_t)(DartOf(block)->ErrorAddress >> 32);
  if (at >= 0x100 && at < 0x140)
    return DartOf(block)->Tcr[(at - 0x100) / 4];
  CHECK(at >= 0x200 && at < 0x300);
  return DartOf(block)->Ttbr[(at - 0x200) / 4];
}

static void FakeWrite32(void *context, DCP_BLOCK_KIND block, uint32_t at,
                        uint32_t value) {
  FAKE_DART *dart;

  (void)context;
  CHECK(Hw.Power);
  if (block == DcpBlockCpu) {
    CHECK(at == 0x44);
    if (value & 0x10 && !(Hw.CpuControl & 0x10) && FakeRun)
      FakeRun();
    if (!(value & 0x10) && (Hw.CpuControl & 0x10) && FakeHalt)
      FakeHalt();
    Hw.CpuControl = value;
    return;
  }
  dart = DartOf(block);
  if (at == 0x40) {
    CHECK(value == dart->Error); /* writing the status clears it */
    dart->Error = 0;
    return;
  }
  /* Set-up only with a stopped coprocessor.  Invalidation is allowed always. */
  CHECK(at == 0x34 || at == 0x20 || !(Hw.CpuControl & 0x10));
  if (at == 0xfc) {
    dart->Enabled = value;
  } else if (at == 0x34) {
    dart->Streams = value;
  } else if (at == 0x20) {
    CHECK(value == 1u << 20 && dart->Streams != 0);
    dart->Command = 0;
    dart->Invalidations++;
    if ((Hw.StuckAfter && --Hw.StuckAfter == 0) || (FakeStuck && FakeStuck()))
      dart->Command = 4;
    Invalidated(dart, dart->Command == 0);
  } else {
    CHECK(!(dart->Config & 1u << 15)); /* a locked DART ignores it */
    if (at >= 0x100 && at < 0x140) {
      dart->Tcr[(at - 0x100) / 4] = value;
    } else {
      CHECK(at >= 0x200 && at < 0x300);
      dart->Ttbr[(at - 0x200) / 4] = value;
    }
  }
}

/* The reset method of the platform. */
static bool FakePulse(void *context) {
  (void)context;
  if (!Hw.Power || Hw.ResetIgnored || (FakeIgnoreReset && FakeIgnoreReset()))
    return false;
  Hw.Resets++;
  if (!Hw.CpuKeepsRunning)
    Hw.CpuControl &= ~0x10u;
  if (FakeReset)
    FakeReset();
  return true;
}

static uint64_t FakeRead64(void *context, DCP_BLOCK_KIND block, uint32_t at) {
  uint8_t endpoint = 0;
  uint64_t message = 0;

  (void)context;
  CHECK(block == DcpBlockCpu && FakePeek(&endpoint, &message, at == 0x8838));
  CHECK(at == 0x8830 || at == 0x8838);
  return at == 0x8830 ? message : endpoint;
}

static void FakeWrite64(void *context, DCP_BLOCK_KIND block, uint32_t at,
                        uint64_t value) {
  (void)context;
  CHECK(block == DcpBlockCpu && (at == 0x8800 || at == 0x8808));
  if (at == 0x8800) {
    Hw.Mail = value;
  } else {
    CHECK(Hw.Room); /* asked before each message */
    Hw.Room = false;
    FakePut((uint8_t)value, Hw.Mail);
  }
}

static void FakeDelay(void *context, uint32_t microseconds) {
  (void)context;
  Hw.Delays += microseconds;
}

static const DCP_IO FakeIo = {NULL,       FakeRead32,  FakeWrite32,
                              FakeRead64, FakeWrite64, FakeDelay};

/* What the hardware finds at an address, from the registers down.  Written
 * from the format description, not from the core's code. */
static bool WalkNoWrite; /* of the last page found */
static bool Walk(uint32_t which, uint32_t stream, uint64_t address,
                 uint64_t *physical, bool *text) {
  const FAKE_DART *dart = &Hw.Dart[which];
  uint32_t root = dart->Ttbr[stream * 4 + (address >> 36)];
  uint64_t entry;
  const MEM *table;

  if (address >> 38 || !(dart->Enabled >> stream & 1) ||
      dart->Tcr[stream] != 0x80 || !(root >> 31))
    return false;
  table = FindMemory((uint64_t)(root & 0x7fffffff) << 12, 0x4000);
  CHECK(table != NULL); /* tables must be memory that exists */
  entry = DcpGet64(table->Cpu +
                   (((uint64_t)(root & 0x7fffffff) << 12) - table->Physical) +
                   (address >> 25 & 0x7ff) * 8);
  if (!(entry & 1))
    return false;
  table = FindMemory(entry & 0xffffffc000ull, 0x4000);
  CHECK(table != NULL);
  entry = DcpGet64(table->Cpu + ((entry & 0xffffffc000ull) - table->Physical) +
                   (address >> 14 & 0x7ff) * 8);
  if (!(entry & 1))
    return false;
  *physical = (entry & 0xffffffc000ull) | (address & 0x3fff);
  *text = (entry & 4) != 0;
  WalkNoWrite = (entry & 0x80) != 0;
  CHECK((entry & ~0xffffffc084ull) == 0xfff0000000003ull);
  return true;
}

/* ---- what the boot firmware left behind ------------------------------------ */

#ifndef BOOT_BASE
#define BOOT_BASE 0x9e0000000ull
#endif
#define TABLES BOOT_BASE /* 8 pages: root, then second level */
#define IMAGE (BOOT_BASE + 0x2338000ull)
#define DATA (BOOT_BASE + 0x2400000ull)
#define FOREIGN 0x877770000ull /* a table of somebody who is gone */
#define ADDRESS_BASE 0xf00000000ull

static void PutEntry(uint64_t table, uint32_t index, uint64_t value) {
  MEM *memory = FindMemory(table, 0x4000);

  CHECK(memory != NULL);
  DcpPut64(memory->Cpu + (table - memory->Physical) + index * 8ull, value);
}

static void BootFirmware(void) {
  for (size_t i = 0; i < MEMS; i++)
    free(Mem[i].Cpu);
  memset(Mem, 0, sizeof(Mem));
  memset(&Hw, 0, sizeof(Hw));
  AddMemory(TABLES, 0x20000, true);
  AddMemory(IMAGE, 0x8000, true);
  AddMemory(DATA, 0x8000, true);
  Hw.Power = true;
  Hw.Dart[0].Config = 1u << 15;
  Hw.Dart[0].Tcr[0] = 0x80;
  Hw.Dart[0].Ttbr[0] = 0x80000000u | (uint32_t)(TABLES >> 12);
  /* Image at address 0, data at 32 MiB; its second page is missing. */
  PutEntry(TABLES, 0, (TABLES + 0x4000) | 1);
  PutEntry(TABLES, 1, (TABLES + 0x8000) | 1);
  PutEntry(TABLES + 0x4000, 0, IMAGE | 0xfff0000000007ull);
  PutEntry(TABLES + 0x4000, 1, (IMAGE + 0x4000) | 0xfff0000000007ull);
  PutEntry(TABLES + 0x8000, 0, DATA | 0xfff0000000003ull);
}

static DCP_BACKEND_CONFIG FakeConfig(const DCP_OS_OPS *os) {
  DCP_BACKEND_CONFIG c;

  memset(&c, 0, sizeof(c));
  c.Row = &DcpHwT8103External;
  c.Io = &FakeIo;
  c.Os = os;
  c.AddressBase = ADDRESS_BASE;
  c.TableStart = TABLES;
  c.TableEnd = TABLES + 0x20000;
  c.SegmentCount = 2;
  c.Segments[0] = (DCP_DART_RANGE){0, IMAGE, 0x8000, true};
  c.Segments[1] = (DCP_DART_RANGE){0x2000000, DATA, 0x8000, false};
  c.FirmwareFirst = 0x10000000;
  c.FirmwareEnd = 0x20000000;
  c.FrameFirst = 0x4000;
  c.FrameEnd = 0xfc000000;
  c.RegisterCount = 7;
  for (uint32_t i = 0; i < 7; i++) {
    c.Registers[i].Physical = 0x270000000ull + i * 0x1000000ull;
    c.Registers[i].Size = i == 0 ? 0x118000 : 0x4000;
  }
  return c;
}

#endif
