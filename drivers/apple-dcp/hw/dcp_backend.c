/* SPDX-License-Identifier: MIT */
#include "dcp_backend.h"

#include <string.h>

#define MAILBOX_MAX 1024u /* far more than it can hold */

/* ---- page tables --------------------------------------------------------- */

static uint64_t *FirmwareTable(void *context, uint64_t physical) {
  DCP_BACKEND *b = context;

  return (uint64_t *)(void *)b->Config.Os->Reserved(b->Config.OsContext,
                                                    physical, DCP_DART_PAGE);
}

static uint64_t *NoTable(void *context, uint64_t physical) {
  (void)context;
  (void)physical;
  return NULL;
}

static bool AllocateTable(void *context, uint64_t **table,
                          uint64_t *physical) {
  DCP_BACKEND *b = context;
  DCP_MEMORY memory;

  if (!b->Config.Os->Allocate(b->Config.OsContext, DCP_DART_PAGE, &memory))
    return false;
  *table = (uint64_t *)(void *)memory.Cpu;
  *physical = memory.Physical;
  return true;
}

static void FreeTable(void *context, uint64_t *table, uint64_t physical) {
  DCP_BACKEND *b = context;
  DCP_MEMORY memory;

  memory.Cpu = (uint8_t *)table;
  memory.Physical = physical;
  memory.Size = DCP_DART_PAGE;
  b->Config.Os->Free(b->Config.OsContext, &memory);
}

static bool InvalidateFirmware(void *context) {
  DCP_BACKEND *b = context;

  return DcpHwInvalidate(b->Config.Io, DcpBlockFirmwareDart,
                         b->Config.Row->FirmwareStream);
}

static bool InvalidateFrames(void *context) {
  DCP_BACKEND *b = context;

  return DcpHwInvalidate(b->Config.Io, DcpBlockDisplayDart,
                         b->Config.Row->ScanoutStream);
}

static bool InvalidatePiodma(void *context) {
  DCP_BACKEND *b = context;

  return DcpHwInvalidate(b->Config.Io, DcpBlockDisplayDart,
                         b->Config.Row->PiodmaStream);
}

static const DCP_DART_OPS FirmwareDartOps = {FirmwareTable, AllocateTable,
                                             FreeTable, InvalidateFirmware};
static const DCP_DART_OPS FrameDartOps = {NoTable, AllocateTable, FreeTable,
                                          InvalidateFrames};
static const DCP_DART_OPS PiodmaDartOps = {NoTable, AllocateTable, FreeTable,
                                           InvalidatePiodma};

/* ---- set-up -------------------------------------------------------------- */

static bool RangeOk(uint64_t first, uint64_t end) {
  return first < end && ((first | end) & (DCP_DART_PAGE - 1u)) == 0;
}

static bool ConfigOk(const DCP_BACKEND_CONFIG *c) {
  uint32_t i;

  if (c->Row == NULL || c->Io == NULL || c->Os == NULL ||
      !RangeOk(c->TableStart, c->TableEnd) ||
      !RangeOk(c->FirmwareFirst, c->FirmwareEnd) || c->FrameFirst == 0 ||
      !RangeOk(c->FrameFirst, c->FrameEnd) || c->SegmentCount == 0 ||
      c->SegmentCount > DCP_BACKEND_MAX_SEGMENTS ||
      c->RegisterCount > DCP_BACKEND_MAX_REGISTERS ||
      c->RegisterCount <= c->Row->Pipe->ScratchRegister ||
      c->RegisterCount <= c->Row->Pipe->DoorbellRegister ||
      ((c->FirmwareFirst | (c->FirmwareEnd - 1u)) & c->AddressBase) != 0)
    return false;
  for (i = 0; i < c->SegmentCount; i++) {
    const DCP_DART_RANGE *s = &c->Segments[i];

    if (s->Size == 0 || ((s->Address | s->Size) & (DCP_DART_PAGE - 1u)) != 0 ||
        /* Our own addresses must not touch the firmware image. */
        (s->Address < c->FirmwareEnd &&
         s->Address + s->Size > c->FirmwareFirst))
      return false;
  }
  for (i = 0; i < c->RegisterCount; i++)
    if (c->Registers[i].Size == 0 ||
        (c->Registers[i].Physical & (DCP_DART_PAGE - 1u)) != 0)
      return false;
  return true;
}

static void FreeRoots(DCP_BACKEND *b) {
  uint32_t i, j;

  for (i = 0; i < 2; i++)
    for (j = 0; j < DCP_DART_MAX_ROOTS; j++)
      if (b->Roots[i][j].Cpu != NULL) {
        b->Config.Os->Free(b->Config.OsContext, &b->Roots[i][j]);
        b->Roots[i][j].Cpu = NULL;
      }
}

DCP_STATUS DcpBackendInit(DCP_BACKEND *b, const DCP_BACKEND_CONFIG *config) {
  const DCP_DART_FORMAT *format;
  uint32_t i, j;

  memset(b, 0, sizeof(*b));
  if (!ConfigOk(config))
    return DcpInvalid;
  b->Config = *config;
  format = config->Row->DartFormat;
  DcpDartInit(&b->Firmware, format, &FirmwareDartOps, b, config->FirmwareFirst,
              config->FirmwareEnd);
  b->Firmware.RegionStart = config->TableStart;
  b->Firmware.RegionEnd = config->TableEnd;
  DcpDartInit(&b->Frames, format, &FrameDartOps, b, config->FrameFirst,
              config->FrameEnd);
  DcpDartInit(&b->Piodma, format, &PiodmaDartOps, b, 0, 0);
  for (i = 0; i < 2; i++)
    for (j = 0; j < format->Roots; j++) {
      if (!config->Os->Allocate(config->OsContext, DCP_DART_PAGE,
                                &b->Roots[i][j])) {
        b->Roots[i][j].Cpu = NULL;
        FreeRoots(b);
        return DcpFull;
      }
      (i == 0 ? &b->Frames : &b->Piodma)->Root[j] =
          (uint64_t *)(void *)b->Roots[i][j].Cpu;
    }
  return DcpOk;
}

static void FreeBlack(DCP_BACKEND *b);

DCP_STATUS DcpBackendFree(DCP_BACKEND *b) {
  if (!b->Touched) { /* no table of ours was ever given to a device */
    FreeRoots(b);
    return DcpOk;
  }
  if (!b->Confirmed ||
      /* The reset stopped the coprocessor, not proven for the scanout. */
      DcpHwClearDart(b->Config.Io, DcpBlockDisplayDart,
                     b->Config.Row->ScanoutStream) != DcpOk ||
      DcpHwClearDart(b->Config.Io, DcpBlockDisplayDart,
                     b->Config.Row->PiodmaStream) != DcpOk)
    return DcpInvalid;
  if (DcpDartRelease(&b->Firmware) != DcpOk ||
      DcpDartRelease(&b->Frames) != DcpOk ||
      DcpDartRelease(&b->Piodma) != DcpOk)
    return DcpInvalid;
  b->Confirmed = false;
  b->Touched = false;
  FreeBlack(b);
  FreeRoots(b);
  return DcpOk;
}

/* ---- reset: the pipe stops, then the tables are put in order --------------- */

static DCP_STATUS InstallRoots(DCP_BACKEND *b, uint32_t which, DCP_DART *dart,
                               uint32_t stream) {
  uint64_t roots[DCP_DART_MAX_ROOTS];
  uint32_t i, count = b->Config.Row->DartFormat->Roots;
  DCP_STATUS status;

  for (i = 0; i < count; i++)
    roots[i] = b->Roots[which][i].Physical;
  status = DcpHwSetDart(b->Config.Io, DcpBlockDisplayDart, stream, roots,
                        count);
  if (status == DcpOk)
    dart->Stale = false; /* confirmed now, with the device stopped */
  return status;
}

/* The roots must be where the boot firmware said its tables are. */
static DCP_STATUS ReadRoots(DCP_BACKEND *b) {
  DCP_DART_STATE state;
  uint32_t i, found = 0;

  DcpHwEnableStream(b->Config.Io, DcpBlockFirmwareDart,
                    b->Config.Row->FirmwareStream);
  DcpHwReadDart(b->Config.Io, DcpBlockFirmwareDart,
                b->Config.Row->FirmwareStream, &state);
  if (!state.Translate || state.Bypass)
    return DcpInvalid;
  for (i = 0; i < b->Config.Row->DartFormat->Roots; i++) {
    b->Firmware.Root[i] = NULL;
    if (!state.RootValid[i])
      continue;
    if (state.Root[i] < b->Config.TableStart ||
        state.Root[i] >= b->Config.TableEnd)
      return DcpInvalid;
    b->Firmware.Root[i] = FirmwareTable(b, state.Root[i]);
    if (b->Firmware.Root[i] == NULL)
      return DcpInvalid;
    found++;
  }
  return found ? DcpOk : DcpInvalid;
}

/* Without power the pulse is refused, and the register is not read. */
static bool StopCpu(DCP_BACKEND *b) {
  b->Step = DcpResetPulse;
  if (!b->Config.Os->PulseReset(b->Config.OsContext))
    return false;
  b->Powered = true;
  b->Step = DcpResetStopped;
  if (DcpHwCpuRuns(b->Config.Io))
    return false;
  b->Step = DcpResetTables;
  return true;
}

/* Whether the reset empties the mailbox is not known.  An old message would be
 * taken for the first one of the new start. */
static bool Drain(const DCP_IO *io) {
  uint8_t endpoint;
  uint64_t message;
  uint32_t i;

  for (i = 0; i < MAILBOX_MAX; i++)
    if (!DcpHwReceive(io, &endpoint, &message))
      return true;
  return false;
}

void DcpBackendSilence(DCP_BACKEND *b) {
  if (!b->Powered)
    return;
  DcpHwHaltCpu(b->Config.Io);
  (void)Drain(b->Config.Io);
}

static DCP_STATUS DoReset(DCP_BACKEND *b) {
  const DCP_BACKEND_CONFIG *c = &b->Config;

  b->Confirmed = false;
  c->Os->WaitInterrupt(c->OsContext);
  /* Nobody answers its interrupts from here on. */
  DcpBackendSilence(b);
  if (!StopCpu(b))
    return DcpInvalid;
  b->Touched = true;
  if (ReadRoots(b) != DcpOk ||
      DcpDartClean(&b->Firmware, c->Segments, c->SegmentCount, &b->Removed) !=
          DcpOk ||
      DcpDartEnsure(&b->Firmware, c->Segments, c->SegmentCount, &b->Added) !=
          DcpOk ||
      InstallRoots(b, 0, &b->Frames, c->Row->ScanoutStream) != DcpOk ||
      InstallRoots(b, 1, &b->Piodma, c->Row->PiodmaStream) != DcpOk)
    return DcpInvalid;
  /* m1n1 resets once more after it had to map a part of the image. */
  if ((b->Added != 0 && !StopCpu(b)) || !Drain(c->Io))
    return DcpInvalid;
  b->Step = DcpResetDone;
  b->Confirmed = true;
  b->Live = true;
  return DcpOk;
}

void DcpBackendPowerOff(DCP_BACKEND *b) {
  b->Confirmed = false;
  b->Live = false;
  b->Powered = false;
}

static DCP_STATUS Reset(void *context) {
  DCP_BACKEND *b = context;
  DCP_STATUS status = DoReset(b);

  /* The pulse may leave messages, and nobody would come to read them. */
  if (status != DcpOk)
    DcpBackendSilence(b);
  return status;
}

/* ---- the other operations ------------------------------------------------ */

static uint64_t Now(void *context) {
  DCP_BACKEND *b = context;

  return b->Config.Os->Now(b->Config.OsContext);
}

static bool Send(void *context, uint8_t endpoint, uint64_t message) {
  return DcpHwSend(((DCP_BACKEND *)context)->Config.Io, endpoint, message);
}

static bool Receive(void *context, uint8_t *endpoint, uint64_t *message) {
  return DcpHwReceive(((DCP_BACKEND *)context)->Config.Io, endpoint, message);
}

static uint64_t WallClock(void *context) {
  DCP_BACKEND *b = context;

  return b->Config.Os->WallClock(b->Config.OsContext);
}

static DCP_STATUS StartCpu(void *context) {
  DCP_BACKEND *b = context;

  if (!b->Confirmed)
    return DcpInvalid;
  b->Confirmed = false;
  /* One that began before the core listened could halt the CPU again. */
  b->Config.Os->WaitInterrupt(b->Config.OsContext);
  return DcpHwStartCpu(b->Config.Io);
}

static bool Allocate(void *context, size_t size, DCP_MEMORY *memory) {
  DCP_BACKEND *b = context;

  return b->Config.Os->Allocate(b->Config.OsContext, size, memory);
}

static void Free(void *context, const DCP_MEMORY *memory) {
  DCP_BACKEND *b = context;

  b->Config.Os->Free(b->Config.OsContext, memory);
}

static DCP_STATUS MapMemory(void *context, DCP_SPACE space, uint64_t physical,
                            uint64_t size, uint64_t alignment,
                            uint64_t *address) {
  DCP_BACKEND *b = context;
  uint64_t base = b->Config.AddressBase, at = *address & ~base;
  DCP_DART *dart = space == DcpSpacePiodma ? &b->Piodma : &b->Firmware;
  DCP_STATUS status;

  if (*address == 0) {
    if (space == DcpSpacePiodma)
      return DcpUnsupported; /* always given: the address of the firmware side */
    status = DcpDartFind(dart, size, alignment, &at);
    if (status != DcpOk)
      return status;
  } else if (space == DcpSpacePiodma) {
    at = *address; /* the register DMA uses the number as it is */
  }
  status = DcpDartMap(dart, at, physical, size, false);
  if (status == DcpInvalid && !dart->Stale)
    return DcpUnsupported; /* refused, nothing was written */
  if (status == DcpOk && space != DcpSpacePiodma)
    *address = at | base;
  return status;
}

static DCP_STATUS UnmapMemory(void *context, DCP_SPACE space, uint64_t address,
                              uint64_t size) {
  DCP_BACKEND *b = context;

  return space == DcpSpacePiodma
             ? DcpDartUnmap(&b->Piodma, address, size)
             : DcpDartUnmap(&b->Firmware, address & ~b->Config.AddressBase,
                            size);
}

static uint8_t *Resolve(void *context, uint64_t address, size_t size) {
  DCP_BACKEND *b = context;
  uint64_t at = address & ~b->Config.AddressBase;
  uint32_t i;

  for (i = 0; i < b->Config.SegmentCount; i++) {
    const DCP_DART_RANGE *s = &b->Config.Segments[i];

    if (at >= s->Address && at - s->Address < s->Size &&
        size <= s->Size - (at - s->Address))
      return b->Config.Os->Reserved(b->Config.OsContext,
                                    s->Physical + (at - s->Address), size);
  }
  return NULL;
}

static bool Register(void *context, uint32_t index, uint64_t *physical,
                     uint64_t *size) {
  const DCP_BACKEND *b = context;

  if (index >= b->Config.RegisterCount)
    return false;
  *physical = b->Config.Registers[index].Physical;
  *size = b->Config.Registers[index].Size;
  return true;
}

static DCP_STATUS Link(void *context, const AXD_PHY_OP *op, uint32_t id) {
  DCP_BACKEND *b = context;

  return b->Config.Os->Link(b->Config.OsContext, op, id);
}

const DCP_HW_OPS DcpBackendOps = {
    .Now = Now,
    .Send = Send,
    .Receive = Receive,
    .WallClock = WallClock,
    .Reset = Reset,
    .StartCpu = StartCpu,
    .Allocate = Allocate,
    .Free = Free,
    .Map = MapMemory,
    .Unmap = UnmapMemory,
    .Resolve = Resolve,
    .Register = Register,
    .Link = Link,
};

/* ---- frames -------------------------------------------------------------- */

DCP_STATUS DcpBackendMapFrame(DCP_BACKEND *b, const uint64_t *pages,
                              uint32_t count, uint64_t *address) {
  DCP_STATUS status;

  *address = 0;
  if (!b->Live)
    return DcpBusy; /* the DART may be without power or hold foreign tables */
  status = DcpDartFind(&b->Frames, (uint64_t)count * DCP_DART_PAGE,
                       DCP_DART_PAGE, address);
  if (status == DcpOk)
    status = DcpDartMapPages(&b->Frames, *address, pages, count, false);
  if (status != DcpOk)
    *address = 0;
  return status;
}

DCP_STATUS DcpBackendUnmapFrame(DCP_BACKEND *b, uint64_t address,
                                uint32_t count) {
  if (!b->Live)
    return DcpBusy;
  return DcpDartUnmap(&b->Frames, address, (uint64_t)count * DCP_DART_PAGE);
}

static void FreeBlack(DCP_BACKEND *b) {
  if (b->Range.Black.Cpu != NULL)
    b->Config.Os->Free(b->Config.OsContext, &b->Range.Black);
  memset(&b->Range, 0, sizeof(b->Range));
}

/* Not confirmed: the black page stays with the tables. */
static DCP_STATUS DropRange(DCP_BACKEND *b) {
  if (b->Frames.Stale ||
      DcpDartUnmap(&b->Frames, b->Range.Address, b->Range.Size) != DcpOk)
    return DcpInvalid;
  FreeBlack(b);
  return DcpOk;
}

DCP_STATUS DcpBackendMapRange(DCP_BACKEND *b, uint64_t physical,
                              uint64_t size) {
  uint64_t address = 0;
  DCP_STATUS status;

  if (!b->Live || b->Range.Ready)
    return DcpBusy;
  if (b->Range.Size != 0 && DropRange(b) != DcpOk)
    return DcpInvalid;
  status = DcpDartFind(&b->Frames, size, DCP_DART_PAGE, &address);
  if (status != DcpOk)
    return status;
  if (!b->Config.Os->Allocate(b->Config.OsContext, DCP_DART_PAGE,
                              &b->Range.Black)) {
    memset(&b->Range, 0, sizeof(b->Range));
    return DcpFull;
  }
  b->Range.Address = address;
  b->Range.Physical = physical;
  b->Range.Size = size;
  b->Range.Shown = true;
  /* Checks the place and builds the tables.  No picture can be read yet. */
  status = DcpDartMapReadOnly(&b->Frames, address, physical, size);
  if (status == DcpOk)
    status = DcpBackendHideRange(b);
  /* What the tables say, not what was asked for. */
  b->Range.ReadOnly =
      status == DcpOk && DcpDartIsReadOnly(&b->Frames, address, size);
  if (status == DcpOk && !b->Range.ReadOnly &&
      b->Frames.Format->NoWriteBits != 0)
    status = DcpInvalid;
  if (status == DcpOk)
    b->Range.Ready = true;
  else
    (void)DropRange(b);
  return status;
}

DCP_STATUS DcpBackendHideRange(DCP_BACKEND *b) {
  DCP_STATUS status;

  if (b->Range.Size == 0)
    return DcpEmpty;
  if (!b->Live)
    return DcpBusy;
  status = DcpDartPoint(&b->Frames, b->Range.Address, b->Range.Black.Physical,
                        b->Range.Size, true);
  if (status == DcpOk)
    b->Range.Shown = false;
  return status;
}

DCP_STATUS DcpBackendShowRange(DCP_BACKEND *b) {
  if (!b->Range.Ready)
    return DcpEmpty;
  if (!b->Live)
    return DcpBusy;
  b->Range.Shown = true;
  return DcpDartPoint(&b->Frames, b->Range.Address, b->Range.Physical,
                      b->Range.Size, false);
}
