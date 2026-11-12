/* SPDX-License-Identifier: MIT */
/*
 * J313 USB-C port controller ("HPM", ADT compatible usbc,cd3217) host
 * interface: a pure, transport-free command sequencer and interrupt-bitmap
 * helpers.
 *
 * Verified contract (source: m1n1 src/tps6598x.c + src/i2c.c, J313 ADT
 * /arm-io/i2c0/hpmBusManager/hpm{0,1}):
 *   - registers are accessed as SMBus block transfers (register byte, then a
 *     length byte, then payload); framing belongs to the transport, this
 *     module works on payloads only;
 *   - CMD1 = 0x08 holds a 4-character command, written in string byte order;
 *   - DATA1 = 0x09 carries command input/output;
 *   - INT_EVENT1 = 0x14, INT_MASK1 = 0x16, INT_CLEAR1 = 0x18 are 9 bytes wide
 *     on this controller family (m1n1 CD3218B12_IRQ_WIDTH);
 *   - POWER_STATE = 0x20, 0 = S0 (active); "SSPS" with data byte 0 requests
 *     S0.
 *
 * Deliberately NOT encoded here: the meaning of individual interrupt bits and
 * of the data/DP status registers.  They are not in any local primary source;
 * see config/j313-hpm-cd3217-candidates.json and DESIGN.md U1.
 */
#ifndef AXD_HPM_H
#define AXD_HPM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AXD_HPM_REG_CMD1 0x08u
#define AXD_HPM_REG_DATA1 0x09u
#define AXD_HPM_REG_INT_EVENT1 0x14u
#define AXD_HPM_REG_INT_MASK1 0x16u
#define AXD_HPM_REG_INT_CLEAR1 0x18u
#define AXD_HPM_REG_POWER_STATE 0x20u

#define AXD_HPM_IRQ_WIDTH 9u
#define AXD_HPM_IRQ_BITS (AXD_HPM_IRQ_WIDTH * 8u)
#define AXD_HPM_MAX_DATA 64u
#define AXD_HPM_POLL_DELAY_US 100u
#define AXD_HPM_POWER_STATE_S0 0u

typedef enum AXD_HPM_IO_KIND {
  AxdHpmIoNone = 0,
  AxdHpmIoWrite,
  AxdHpmIoRead,
  AxdHpmIoDelay,
} AXD_HPM_IO_KIND;

/* One transport operation the caller must perform, then report back. */
typedef struct AXD_HPM_IO {
  AXD_HPM_IO_KIND Kind;
  uint8_t Register;
  uint8_t Length;
  const uint8_t *WriteData; /* valid for AxdHpmIoWrite, owned by the command */
  uint32_t DelayUs;         /* valid for AxdHpmIoDelay */
} AXD_HPM_IO;

typedef enum AXD_HPM_CMD_STATE {
  AxdHpmCmdIdle = 0,
  AxdHpmCmdWriteData,
  AxdHpmCmdWriteCommand,
  AxdHpmCmdPoll,
  AxdHpmCmdPollDelay,
  AxdHpmCmdReadData,
  AxdHpmCmdDone,
  AxdHpmCmdFailedInvalid,    /* controller answered "!CMD" */
  AxdHpmCmdFailedUnexpected, /* CMD1 neither 0, the command, nor "!CMD" */
  AxdHpmCmdFailedTimeout,
  AxdHpmCmdFailedIo,
} AXD_HPM_CMD_STATE;

typedef enum AXD_HPM_STATUS {
  AxdHpmOk = 0,
  AxdHpmInvalidParameter,
  AxdHpmBusy,
} AXD_HPM_STATUS;

typedef struct AXD_HPM_CMD {
  AXD_HPM_CMD_STATE State;
  uint8_t Command[4];
  uint8_t Input[AXD_HPM_MAX_DATA];
  uint8_t InputLength;
  uint8_t Output[AXD_HPM_MAX_DATA];
  uint8_t OutputLength;
  uint32_t Polls;
  uint32_t MaxPolls;
  uint32_t LastCmd1; /* raw little-endian CMD1 value of the last poll */
} AXD_HPM_CMD;

AXD_HPM_STATUS AxdHpmCmdStart(AXD_HPM_CMD *cmd, const char command[4],
                              const uint8_t *input, size_t inputLength,
                              size_t outputLength, uint32_t maxPolls);

/* Returns true and fills *io while the command needs a transport operation;
 * false once the command reached a terminal state. */
bool AxdHpmCmdNext(const AXD_HPM_CMD *cmd, AXD_HPM_IO *io);

/* Report the result of the operation returned by AxdHpmCmdNext.  For reads,
 * data/length is the payload (without the SMBus length byte). */
void AxdHpmCmdComplete(AXD_HPM_CMD *cmd, bool ioOk, const uint8_t *data,
                       size_t length);

bool AxdHpmCmdIsTerminal(AXD_HPM_CMD_STATE state);

/* Interrupt bitmaps are AXD_HPM_IRQ_WIDTH bytes, bit n = byte n/8, bit n%8. */
bool AxdHpmIrqTest(const uint8_t bitmap[AXD_HPM_IRQ_WIDTH], uint32_t bit);
void AxdHpmIrqSet(uint8_t bitmap[AXD_HPM_IRQ_WIDTH], uint32_t bit);
/* pending = event & mask; returns true if any bit pending. */
bool AxdHpmIrqPending(const uint8_t event[AXD_HPM_IRQ_WIDTH],
                      const uint8_t mask[AXD_HPM_IRQ_WIDTH],
                      uint8_t pending[AXD_HPM_IRQ_WIDTH]);

#endif
