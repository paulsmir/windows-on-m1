/* SPDX-License-Identifier: MIT */
/*
 * Registers around a DCP: mailbox, CPU, DART.  Power and reset are not here:
 * their words share a block with other devices, so the platform changes them.  The operating system
 * part maps the blocks and supplies the accessors; nothing here waits longer
 * than the few microseconds written in dcp_hw.c.
 *
 * Offsets and sequences: this project's m1n1 src/asc.c and src/dart.c (MIT);
 * Asahi Linux drivers/gpu/drm/apple/dcp.c (GPL-2.0-only OR MIT).
 */
#ifndef DCP_HW_H
#define DCP_HW_H

#include "dcp_core.h"
#include "dcp_dart.h"

typedef enum DCP_BLOCK_KIND {
  DcpBlockCpu = 0,      /* coprocessor control and mailbox */
  DcpBlockFirmwareDart, /* DART of the coprocessor */
  DcpBlockDisplayDart,  /* DART of the scanout and of the register DMA */
  DcpBlockCount,
} DCP_BLOCK_KIND;

typedef struct DCP_IO {
  void *Context;
  uint32_t (*Read32)(void *context, DCP_BLOCK_KIND block, uint32_t offset);
  void (*Write32)(void *context, DCP_BLOCK_KIND block, uint32_t offset,
                  uint32_t value);
  uint64_t (*Read64)(void *context, DCP_BLOCK_KIND block, uint32_t offset);
  void (*Write64)(void *context, DCP_BLOCK_KIND block, uint32_t offset,
                  uint64_t value);
  void (*Delay)(void *context, uint32_t microseconds);
} DCP_IO;

/* ---- chips --------------------------------------------------------------- */

typedef struct DCP_HW_ROW {
  const DCP_PIPE_ROW *Pipe;
  const DCP_DART_FORMAT *DartFormat;
  uint32_t FirmwareStream; /* stream of the coprocessor */
  uint32_t ScanoutStream;
  uint32_t PiodmaStream;
} DCP_HW_ROW;

extern const DCP_PIPE_ROW DcpPipeT8103External;
extern const DCP_HW_ROW DcpHwT8103External;

/* ---- mailbox and CPU ----------------------------------------------------- */

bool DcpHwSend(const DCP_IO *io, uint8_t endpoint, uint64_t message);
bool DcpHwReceive(const DCP_IO *io, uint8_t *endpoint, uint64_t *message);
DCP_STATUS DcpHwStartCpu(const DCP_IO *io);
bool DcpHwCpuRuns(const DCP_IO *io);
/* Stops the CPU where it is.  No proof for memory: only a reset is one. */
void DcpHwHaltCpu(const DCP_IO *io);

/* ---- DART ---------------------------------------------------------------- */

typedef struct DCP_DART_STATE {
  bool Locked;    /* the configuration cannot be changed until the next boot */
  bool Translate; /* page tables are in use */
  bool Bypass;
  bool RootValid[DCP_DART_MAX_ROOTS];
  uint64_t Root[DCP_DART_MAX_ROOTS]; /* physical */
} DCP_DART_STATE;

void DcpHwReadDart(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream,
                   DCP_DART_STATE *state);
/* Installs one root and switches translation on.  Not on a locked DART. */
DCP_STATUS DcpHwSetDart(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream,
                        const uint64_t *roots, uint32_t count);
/* Lets a stream through; TCR decides what it may reach. */
void DcpHwEnableStream(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream);
/* The stream reaches nothing any more.  Then its roots may be freed. */
DCP_STATUS DcpHwClearDart(const DCP_IO *io, DCP_BLOCK_KIND dart,
                          uint32_t stream);
typedef struct DCP_DART_FAULT {
  uint32_t Status;
  uint32_t Stream;
  uint64_t Address;
} DCP_DART_FAULT;

/* Reads and clears a translation fault.  Interrupt level. */
bool DcpHwTakeFault(const DCP_IO *io, DCP_BLOCK_KIND dart,
                    DCP_DART_FAULT *fault);
/* Two registers belong together: callers of one DART must be serialized. */
bool DcpHwInvalidate(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream);

#endif
