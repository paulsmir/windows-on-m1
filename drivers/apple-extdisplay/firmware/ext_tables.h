/* SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT */
/*
 * What the firmware tells Windows about the USB-C ports and display pipes that
 * Windows owns, taken from the live Apple device tree:
 *   APPT  the ports        (layout: drivers/apple-typec/hw/atc_table.h)
 *   APDP  the pipes        (layout: drivers/apple-dcp/hw/dcp_table.h)
 *   SSDT  data only, in \_SB, for the ASL of the ports and of the GPU:
 *           XOWN  Integer  the owner mark as the hypervisor gave it
 *           XUR<n> Buffer  resources of port n
 *           XPRS  Buffer   resources of all pipes, for behind those of the GPU
 *           XPWR  Package  address of the power word of pipe 1, 2, ... or 0
 *
 * Portable C without a runtime library: the same file is compiled into Mu and
 * into the host test (tests/test_ext_tables.py).
 */
#ifndef EXT_TABLES_H
#define EXT_TABLES_H

#include <stddef.h>
#include <stdint.h>

/*
 * The owner mark, a 32-bit read of the hypervisor's emulated UART page.
 * 0x5458ppPP: bit n of PP = USB-C port n, bit n of pp = external pipe n
 * (dispext<n>) belong to Windows.  Any other value: nothing does.
 */
#define EXT_MARK_OFFSET 0xf10u
#define EXT_MARK_MAGIC 0x5458u
#define EXT_MARK_VALID(mark) (((mark) >> 16) == EXT_MARK_MAGIC)
#define EXT_MARK_PORTS(mark) ((mark) & 0xffu)
#define EXT_MARK_PIPES(mark) ((mark) >> 8 & 0xffu)

typedef struct EXT_INPUT {
  const uint8_t *Tree; /* the device tree; Size is an upper limit */
  size_t TreeSize;
  uint32_t Mark;
  /* The only guest memory below 4 GiB, and what stands behind it. */
  uint64_t LowGuest, LowPhysical, LowSize;
  /* One 32-bit read, for the trim fuses: other widths raise an SError. */
  uint32_t (*Read32)(void *context, uint64_t address);
  void *Context;
} EXT_INPUT;

typedef enum EXT_STATUS {
  ExtOk = 0,
  ExtNotOurs,  /* no mark, or none of this kind */
  ExtTree,     /* a node or property is missing or damaged */
  ExtUnknown,  /* a chip without a row here */
  ExtNoRoom,
} EXT_STATUS;

EXT_STATUS ExtPortTable(const EXT_INPUT *in, uint8_t *out, size_t room,
                        size_t *length);
EXT_STATUS ExtPipeTable(const EXT_INPUT *in, uint8_t *out, size_t room,
                        size_t *length);
/* complete 0: only XOWN.  The ports are the hypervisor's no longer, and without
 * the tables nobody else can use them. */
EXT_STATUS ExtNames(const EXT_INPUT *in, int complete, uint8_t *out, size_t room,
                    size_t *length);

#endif
