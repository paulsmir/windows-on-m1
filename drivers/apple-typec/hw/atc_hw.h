/* SPDX-License-Identifier: MIT */
/*
 * Registers around a USB-C port: I2C bus, port controller, display crossbar,
 * USB controller.  The operating system part maps the blocks and supplies the
 * accessors.  Everything runs at passive level; waits have a limit.
 *
 * Offsets and sequences: this project's m1n1 src/i2c.c, src/tps6598x.c,
 * src/tbx_dpxbar_plan.c, src/hv_usb_dwc3_seq.c, src/hv_apgpio_filter.c (MIT).  The crossbar's
 * disconnect order: Asahi Linux drivers/mux/apple-display-crossbar.c
 * (GPL-2.0-only OR MIT), read for its facts.
 */
#ifndef ATC_HW_H
#define ATC_HW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "axd_hpm.h"

typedef enum ATC_BLOCK {
  AtcBlockI2c = 0,
  AtcBlockUsb, /* xHCI registers first, the core's own from 0xc100 */
  AtcBlockCrossbar,
  AtcBlockPins, /* the pin controller; shared with other drivers */
  AtcBlockPipe, /* switch between USB controller and PHY */
  AtcBlockCount,
} ATC_BLOCK;

typedef struct ATC_IO {
  void *Context;
  uint32_t (*Read32)(void *context, ATC_BLOCK block, uint32_t offset);
  void (*Write32)(void *context, ATC_BLOCK block, uint32_t offset,
                  uint32_t value);
  void (*Delay)(void *context, uint32_t microseconds); /* at least so long */
} ATC_IO;

/* ---- I2C bus and port controller ------------------------------------------ */

/* The callers of one bus must be serialized.  size: 1 to 64. */
bool AtcI2cRead(const ATC_IO *io, uint8_t address, uint8_t reg, uint8_t *data,
                size_t size);
bool AtcI2cWrite(const ATC_IO *io, uint8_t address, uint8_t reg,
                 const uint8_t *data, size_t size);

/* Wakes the controller and lets it report cable and data changes. */
bool AtcControllerStart(const ATC_IO *io, uint8_t address,
                        const AXD_HPM_PROFILE *profile);
/* No more interrupts. */
bool AtcControllerStop(const ATC_IO *io, uint8_t address,
                       const AXD_HPM_PROFILE *profile);
/* Is this controller holding the shared interrupt line? */
bool AtcControllerPending(const ATC_IO *io, uint8_t address,
                          const AXD_HPM_PROFILE *profile, bool *pending);
/* Clears what is pending, then reads the state: a change in between raises a
 * new interrupt.  The two events are valid even if the result is false. */
bool AtcControllerRead(const ATC_IO *io, uint8_t address,
                       const AXD_HPM_PROFILE *profile, uint32_t *status,
                       uint32_t *dataStatus, bool *plugEvent, bool *dataEvent,
                       bool *anyEvent);

/* ---- interrupt pin --------------------------------------------------------- */

/* Only the registers of this one pin are ever written. */
/* False if another pin uses the group: its interrupts would arrive here. */
bool AtcPinGroupFree(const ATC_IO *io, uint32_t count, uint32_t pin,
                     uint32_t group);
/* Input, active low; masked or not. */
void AtcPinSet(const ATC_IO *io, uint32_t pin, uint32_t group, bool enable);
bool AtcPinFired(const ATC_IO *io, uint32_t pin, uint32_t group);
void AtcPinClear(const ATC_IO *io, uint32_t pin, uint32_t group);

/* ---- display crossbar ------------------------------------------------------ */

typedef struct ATC_CROSSBAR_ROW {
  uint32_t Inputs;  /* display pipes it knows */
  uint32_t Tunable; /* written before the first route */
} ATC_CROSSBAR_ROW;

extern const ATC_CROSSBAR_ROW AtcCrossbarT8103;

/* Outputs of the crossbar of one port. */
#define ATC_CROSSBAR_PHY 0u /* the port's own DisplayPort lanes */
#define ATC_CROSSBAR_OUTPUTS 3u
#define ATC_CROSSBAR_NONE 0xffu

/* previous: the input this output had, or ATC_CROSSBAR_NONE. */
bool AtcCrossbarConnect(const ATC_IO *io, const ATC_CROSSBAR_ROW *row,
                        uint32_t output, uint32_t input, uint32_t previous);
bool AtcCrossbarDisconnect(const ATC_IO *io, const ATC_CROSSBAR_ROW *row,
                           uint32_t output, uint32_t previous);

/* ---- USB controller --------------------------------------------------------- */

/* Out of reset already, USB 2 PHY in host mode.  The core becomes a host; the
 * xHCI part is reset by its own driver. */
bool AtcUsbStartHost(const ATC_IO *io);
/* The state of its reset; readable at any time. */
bool AtcUsbReleased(const ATC_IO *io);
/* Before the reset. */
void AtcUsbStop(const ATC_IO *io);
/* True only if the registers prove that no transfer runs. */
bool AtcXhciHalted(const ATC_IO *io);
void AtcXhciStop(const ATC_IO *io);

#endif
