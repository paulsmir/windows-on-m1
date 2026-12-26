/* SPDX-License-Identifier: MIT */
/*
 * The machine's USB-C ports as the firmware describes them: ACPI table "APPT".
 * The firmware builds it from the Apple device tree; the driver holds no
 * address, pin or tuning value of its own.
 *
 * Layout, little endian, without gaps:
 *   ATC_TABLE_HEADER
 *   ATC_TABLE_PORT    [PortCount]     ascending Port
 *   ATC_TABLE_RANGE   [RangeCount]    ascending Guest
 *   atcphy_tunable_entry [TunableCount]
 *
 * A table that is incomplete or contradicts itself is refused as a whole.
 */
#ifndef ATC_TABLE_H
#define ATC_TABLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "atc_hw.h"
#include "atcphy.h"
#include "dcp_dart.h"

#define ATC_TABLE_SIGNATURE 0x54505041u /* "APPT" */
#define ATC_TABLE_VERSION 1u
#define ATC_TABLE_NAME 24u
#define ATC_TABLE_MAX_PORTS 8u
#define ATC_TABLE_MAX_RANGES 64u
#define ATC_TABLE_MAX_PIPES 4u
#define ATC_TABLE_NO_INPUT 0xffffffffu

typedef struct ATC_TABLE_HEADER {
  uint32_t Signature; /* the usual 36 bytes of an ACPI table */
  uint32_t Length;
  uint8_t Revision;
  uint8_t Checksum;
  uint8_t Oem[26];
  uint16_t Version;
  uint16_t HeaderSize;
  uint32_t PortCount;
  uint32_t PortSize;
  uint32_t RangeCount;
  uint32_t RangeSize;
  uint32_t TunableCount;
  uint32_t TunableSize;
} ATC_TABLE_HEADER;

typedef enum ATC_OWNER {
  AtcOwnerHypervisor = 1, /* this driver touches none of the port's hardware */
  AtcOwnerWindows = 2,
} ATC_OWNER;

/* The first ones are the blocks of ATC_IO. */
typedef enum ATC_TABLE_BLOCK {
  AtcTableI2c = AtcBlockI2c,
  AtcTableUsb = AtcBlockUsb,
  AtcTableCrossbar = AtcBlockCrossbar,
  AtcTablePins = AtcBlockPins,
  AtcTablePipe = AtcBlockPipe, /* also a part of the PHY */
  AtcTablePhyCore,
  AtcTablePhyAxi,
  AtcTablePhyUsb2,
  AtcTablePhyDp,
  AtcTableDart0,
  AtcTableDart1,
  AtcTableBlockCount,
} ATC_TABLE_BLOCK;

typedef enum ATC_TABLE_TUNABLES {
  AtcTunableAxi = 0, /* offsets from the AXI block, all others from the core */
  AtcTunableCommonA,
  AtcTunableCommonB,
  AtcTunableUsb3Lane0,
  AtcTunableUsb3Lane1,
  AtcTunableDpLane0,
  AtcTunableDpLane1,
  AtcTunableUsb4Lane0,
  AtcTunableUsb4Lane1,
  AtcTunableCount,
} ATC_TABLE_TUNABLES;

typedef struct ATC_TABLE_AREA {
  uint64_t Base;
  uint64_t Size;
} ATC_TABLE_AREA;

typedef struct ATC_TABLE_SLICE {
  uint32_t First;
  uint32_t Count;
} ATC_TABLE_SLICE;

typedef struct ATC_TABLE_PORT {
  uint32_t Port;
  uint32_t Owner;
  uint32_t Address; /* of the port controller on its bus */
  uint32_t Pin;     /* its interrupt pin; ports may share it */
  uint32_t PinCount;
  uint32_t PinGroup;
  uint32_t DartStream[2];
  /* Crossbar input of each display pipe, or ATC_TABLE_NO_INPUT. */
  uint32_t PipeInput[ATC_TABLE_MAX_PIPES];
  /* The names of the device tree, zero filled. */
  char Controller[ATC_TABLE_NAME];
  char Bus[ATC_TABLE_NAME];
  char Pins[ATC_TABLE_NAME];
  char Phy[ATC_TABLE_NAME];
  char Usb[ATC_TABLE_NAME];
  char Crossbar[ATC_TABLE_NAME];
  char Dart[ATC_TABLE_NAME];
  ATC_TABLE_AREA Block[AtcTableBlockCount];
  ATC_TABLE_SLICE Tunables[AtcTunableCount];
} ATC_TABLE_PORT;

/* Memory of Windows below 4 GiB and what stands behind it. */
typedef struct ATC_TABLE_RANGE {
  uint64_t Guest;
  uint64_t Physical;
  uint64_t Size;
} ATC_TABLE_RANGE;

_Static_assert(sizeof(ATC_TABLE_HEADER) == 64, "table layout");
_Static_assert(sizeof(ATC_TABLE_PORT) == 464, "table layout");
_Static_assert(sizeof(ATC_TABLE_RANGE) == 24, "table layout");
_Static_assert(sizeof(struct atcphy_tunable_entry) == 12, "table layout");

/* What this driver knows about the names of a port. */
typedef struct ATC_PORT_ROWS {
  const AXD_HPM_PROFILE *Controller;
  const ATC_CROSSBAR_ROW *Crossbar;
  const DCP_DART_FORMAT *Dart;
} ATC_PORT_ROWS;

typedef struct ATC_TABLE {
  const ATC_TABLE_HEADER *Header;
  const ATC_TABLE_PORT *Ports;
  const ATC_TABLE_RANGE *Ranges;
  const struct atcphy_tunable_entry *Tunables;
} ATC_TABLE;

typedef enum ATC_TABLE_STATUS {
  AtcTableOk = 0,
  AtcTableShape,   /* length, checksum, version, sizes */
  AtcTableOwner,
  AtcTableUnknown, /* a name this driver has no row for */
  AtcTableArea,    /* block missing, too small, not aligned or overlapping */
  AtcTablePinError,
  AtcTableTuning,
  AtcTableMemory,
} ATC_TABLE_STATUS;

/* data: 8-byte aligned; must stay while *table is used. */
ATC_TABLE_STATUS AtcTableOpen(ATC_TABLE *table, const void *data, size_t size);

/* The port whose USB controller is at this address, or NULL. */
const ATC_TABLE_PORT *AtcTableFindUsb(const ATC_TABLE *table, uint64_t base);

bool AtcTableRows(const ATC_TABLE_PORT *port, ATC_PORT_ROWS *rows);

void AtcTableTunables(const ATC_TABLE *table, const ATC_TABLE_PORT *port,
                      struct atcphy_tunables *tunables);

/* What the USB controller has to address to reach memory of Windows: the
 * piece from guest on that is contiguous.  0: not in the table. */
uint64_t AtcTableTranslate(const ATC_TABLE *table, uint64_t guest,
                           uint64_t size, uint64_t *physical);

#endif
