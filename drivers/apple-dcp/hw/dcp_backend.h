/* SPDX-License-Identifier: MIT */
/*
 * The direct backend of one pipe: DCP_HW_OPS on top of the registers, the page
 * tables and a few functions of the operating system.
 *
 * It owns the entries it adds to the coprocessor's DART and the whole tables
 * of the display DART.  It never writes the roots of the coprocessor's DART:
 * the boot firmware locks them.
 *
 * Serialize everything of one backend: the frame functions below, Init, Free,
 * and DcpCoreStart, DcpCoreReset and DcpCoreRun(passive = true) of its core.
 */
#ifndef DCP_BACKEND_H
#define DCP_BACKEND_H

#include "dcp_hw.h"

typedef struct DCP_OS_OPS {
  uint64_t (*Now)(void *context);       /* microseconds, monotonic */
  uint64_t (*WallClock)(void *context); /* milliseconds since 1970 */
  /* Zeroed, uncached, physically contiguous, 16 KiB aligned. */
  bool (*Allocate)(void *context, size_t size, DCP_MEMORY *memory);
  void (*Free)(void *context, const DCP_MEMORY *memory);
  /* CPU view of memory that the boot firmware reserved, or NULL. */
  uint8_t *(*Reserved)(void *context, uint64_t physical, uint64_t size);
  DCP_STATUS (*Link)(void *context, const AXD_PHY_OP *op, uint32_t id);
  /* Returns when no DcpCoreInterrupt that began earlier still runs. */
  void (*WaitInterrupt)(void *context);
  /*
   * Reset pulse of the pipe's CPU domain, through ACPI.  False if the domain
   * is not powered or the reset was not seen.
   */
  bool (*PulseReset)(void *context);
} DCP_OS_OPS;

#define DCP_BACKEND_MAX_SEGMENTS 8u
#define DCP_BACKEND_MAX_REGISTERS 8u

typedef struct DCP_REGISTER_RANGE {
  uint64_t Physical;
  uint64_t Size;
} DCP_REGISTER_RANGE;

/* From the platform table.  Missing or contradictory data: Init refuses. */
typedef struct DCP_BACKEND_CONFIG {
  const DCP_HW_ROW *Row;
  const DCP_IO *Io;
  const DCP_OS_OPS *Os;
  void *OsContext;
  /* Bits that the coprocessor adds to every address of its DART. */
  uint64_t AddressBase;
  /* Tables of the coprocessor's DART as the boot firmware reserved them. */
  uint64_t TableStart, TableEnd;
  /* Firmware image: mapped by the boot firmware, kept for ever. */
  uint32_t SegmentCount;
  DCP_DART_RANGE Segments[DCP_BACKEND_MAX_SEGMENTS];
  /* Free address ranges, without AddressBase. */
  uint64_t FirmwareFirst, FirmwareEnd;
  uint64_t FrameFirst, FrameEnd;
  uint32_t RegisterCount;
  DCP_REGISTER_RANGE Registers[DCP_BACKEND_MAX_REGISTERS];
} DCP_BACKEND_CONFIG;

/* What a reset has reached; with DcpResetDone everything was confirmed. */
typedef enum DCP_RESET_STEP {
  DcpResetNone = 0,
  DcpResetPulse,   /* the pulse was not seen, or not allowed */
  DcpResetStopped, /* the processor runs in spite of the pulse */
  DcpResetTables,  /* it has stopped; its DARTs or mailbox are not in order */
  DcpResetDone,
} DCP_RESET_STEP;

typedef struct DCP_BACKEND {
  DCP_BACKEND_CONFIG Config;
  DCP_DART Firmware, Frames, Piodma;
  DCP_MEMORY Roots[2][DCP_DART_MAX_ROOTS]; /* frames, register DMA */
  struct {
    uint64_t Address, Physical, Size; /* Size 0: no range */
    DCP_MEMORY Black;
    bool Ready; /* completely made; else DcpBackendMapRange makes it again */
    bool ReadOnly;
    bool Shown; /* or not proved to be hidden */
  } Range;
  DCP_RESET_STEP Step; /* of the last reset */
  bool Confirmed; /* the last reset was confirmed and all DARTs are clean */
  bool Touched;   /* a DART was written since Init */
  bool Powered;   /* a reset pulse worked: its registers can be used */
  bool Live;      /* a reset was confirmed since then: also the frames' DART */
  uint32_t Removed; /* left-over entries found at the last reset */
  uint32_t Added;   /* segments that were not mapped */
} DCP_BACKEND;

extern const DCP_HW_OPS DcpBackendOps; /* context: DCP_BACKEND */

/*
 * Halts the CPU and empties its mailbox, so that its interrupt line, which is
 * level-triggered, goes down.  For an interrupt that nobody can answer: the
 * core's inbox is full, or a reset failed.  Any IRQL.  It proves nothing about
 * memory.
 */
void DcpBackendSilence(DCP_BACKEND *backend);

/* Checks the configuration and allocates the roots.  No register access. */
DCP_STATUS DcpBackendInit(DCP_BACKEND *backend,
                          const DCP_BACKEND_CONFIG *config);
/* After Init, or after a confirmed reset with all frames unmapped. */
DCP_STATUS DcpBackendFree(DCP_BACKEND *backend);

/*
 * Call it before the power goes, with the core stopped.  First unmap all retired
 * frames and hide the range: from here on that is refused, and nothing is mapped
 * until the next confirmed reset.  To end for good, call DcpBackendFree before.
 */
void DcpBackendPowerOff(DCP_BACKEND *backend);

/* Mapping of a frame for the scanout.  pages: 16 KiB each.  DcpBusy without a
 * confirmed reset since the power came. */
DCP_STATUS DcpBackendMapFrame(DCP_BACKEND *backend, const uint64_t *pages,
                              uint32_t count, uint64_t *address);
/*
 * One contiguous range that all pictures lie in, read-only for the display if
 * the DART can do that.
 * It is always mapped; hidden, every address of it shows one black page.  So
 * nothing faults, and hiding it is the proof that no picture is read any more.
 */
/* Hidden at first.  Range.ReadOnly says whether this DART can forbid writing.
 * DcpBusy: no confirmed reset yet, or it is there already.  After any other
 * failure it can be tried again, best after a reset. */
DCP_STATUS DcpBackendMapRange(DCP_BACKEND *backend, uint64_t physical,
                              uint64_t size);
/* DcpOk: confirmed.  Anything else: call it again, or reset first. */
DCP_STATUS DcpBackendHideRange(DCP_BACKEND *backend);
/* The core must hold no frame from before the range was hidden: the display
 * would show that memory again. */
DCP_STATUS DcpBackendShowRange(DCP_BACKEND *backend);

/* After FrameRetired, and before the memory is given back.  Anything but
 * DcpOk: the memory must be kept. */
DCP_STATUS DcpBackendUnmapFrame(DCP_BACKEND *backend, uint64_t address,
                                uint32_t count);

#endif
