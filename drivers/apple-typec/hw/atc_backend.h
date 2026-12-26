/* SPDX-License-Identifier: MIT */
/*
 * The hardware half of ATC_PORT_OPS: joins PHY, USB controller, crossbar, port
 * controller and the USB controller's DARTs of one port.  Serialized by the
 * caller together with the port's core.
 */
#ifndef ATC_BACKEND_H
#define ATC_BACKEND_H

#include "atc_port.h"
#include "atc_table.h"
#include "dcp_hw.h"

#define ATC_DARTS 2u

typedef struct ATC_OS_OPS {
  /* One zeroed, uncached page of 16 KiB; Physical is what a device uses. */
  bool (*AllocatePage)(void *context, uint64_t **page, uint64_t *physical);
  void (*FreePage)(void *context, uint64_t *page, uint64_t physical);
} ATC_OS_OPS;

typedef struct ATC_BACKEND_CONFIG {
  const ATC_TABLE *Table;
  const ATC_TABLE_PORT *Port;
  ATC_IO Io;
  DCP_IO DartIo[ATC_DARTS]; /* the block argument is ignored */
  struct atcphy_regs Phy;   /* mapped addresses */
  const ATC_OS_OPS *Os;
  void *OsContext;
} ATC_BACKEND_CONFIG;

typedef struct ATC_BACKEND {
  ATC_BACKEND_CONFIG Config;
  ATC_PORT_ROWS Rows;
  struct atcphy_tunables Tunables;
  atcphy_dev_t *Phy;
  DCP_DART Dart; /* one set of tables for both DARTs */
  uint64_t Root;
  bool DartWritten; /* a DART was given our tables */
  bool DartOpen;    /* a DART may use the tables */
  bool Released;    /* the USB controller is out of reset */
  uint32_t Input;   /* of the crossbar, or ATC_CROSSBAR_NONE */
} ATC_BACKEND;

/* No register access.  False: nothing is left allocated. */
bool AtcBackendInit(ATC_BACKEND *b, const ATC_BACKEND_CONFIG *config);

/* Memory of Windows that a USB transfer may use.  All of it before the first
 * AtcBackendTakeOver.  Whole DART pages: neighbours of a page that belongs to
 * Windows only in part are reachable too.  Above 4 GiB: ignored. */
bool AtcBackendAddMemory(ATC_BACKEND *b, uint64_t start, uint64_t size);

/* Whatever an earlier owner left behind: USB stopped, everything off.  Also
 * after a loss of power.  False: the USB controller does not stop, nothing was
 * changed. */
bool AtcBackendTakeOver(ATC_BACKEND *b);

/* After the port is off, while the DARTs still have power. */
bool AtcBackendDartClose(ATC_BACKEND *b);

/* No register access.  False: a DART was not closed and may still use the
 * tables, so they stay allocated for ever. */
bool AtcBackendFree(ATC_BACKEND *b);

/* The members of ATC_PORT_OPS with these names. */
bool AtcBackendReadController(ATC_BACKEND *b, ATC_CONTROLLER *controller);
bool AtcBackendPhySet(ATC_BACKEND *b, AXD_PHY_MODE mode, bool flipped);
bool AtcBackendUsbUp(ATC_BACKEND *b, bool superSpeed);
void AtcBackendUsbDown(ATC_BACKEND *b);
bool AtcBackendXhciHalted(ATC_BACKEND *b);
void AtcBackendXhciStop(ATC_BACKEND *b);
bool AtcBackendDartReady(ATC_BACKEND *b);
bool AtcBackendRoute(ATC_BACKEND *b, uint32_t pipe);
void AtcBackendUnroute(ATC_BACKEND *b);
bool AtcBackendLinkRate(ATC_BACKEND *b, uint32_t mbps);

#endif
