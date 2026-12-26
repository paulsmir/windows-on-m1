/* SPDX-License-Identifier: MIT */
/*
 * Apple USB-C port controller ("HPM") host interface: a pure,
 * transport-free command sequencer, interrupt-bitmap helpers and a status
 * decoder driven by a per-controller-family profile (AXD_HPM_PROFILE).  The
 * transport (I2C on M1/M2, SPMI on later SoCs per m1n1 usb.c) is the
 * caller's; a controller variant with other bit positions adds a profile.
 *
 * Verified contract of the CD321x profile (source: m1n1 src/tps6598x.c +
 * src/i2c.c, the MacBook Air M1 ADT, compatible usbc,cd3217):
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
 * Status registers and Apple (CD321x) interrupt bits (source: Asahi Linux
 * drivers/usb/typec/tipd/{core.c,tps6598x.h} at 77cb8f2, GPL-2.0, read for
 * behaviour only; register facts, no code):
 *   - STATUS 0x1a (4 bytes): bit 0 plug present, bit 4 plug upside down,
 *     bit 6 our data role is host;
 *   - DATA_STATUS 0x5f (4 bytes): bit 5 USB3, bit 7 we are the device,
 *     bit 8 DP connection, bits 11:10 DP pin assignment, bit 14 HPD IRQ, bit 15 HPD level (CD321x), bit 16
 *     Thunderbolt, bit 23 USB4 (CD321x); the spec pin assignment is
 *     (bits 11:10 << 1) | bit 5: 0 = E, 1 = F, 2 = C, 3 = D, 4 = A, 6 = B;
 *   - DP_SID_STATUS 0x58 (17 bytes): mode status, status TX/RX, configure,
 *     mode data VDOs;
 *   - INT_EVENT1 Apple bits: 1 plug, 8 status, 9 power status, 10 data status;
 *   - CMD1 reads "!CMD" (little-endian 0x444d4321) for an unknown command.
 * Observed on hardware 2026-11-13 (EXP2396, guest run, DP-alt-mode dock on
 * port 1): STATUS 0x108282ff, DATA_STATUS 0x00008573 decode as plug present,
 * source/DFP, DP connected, pin D, HPD high.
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
#define AXD_HPM_REG_STATUS 0x1au
#define AXD_HPM_REG_POWER_STATUS 0x3fu
#define AXD_HPM_REG_DP_SID_STATUS 0x58u
#define AXD_HPM_REG_DATA_STATUS 0x5fu
#define AXD_HPM_DP_SID_STATUS_SIZE 17u
#define AXD_HPM_REG_RX_IDENTITY_SOP 0x48u /* status + PD Discover Identity VDOs */
#define AXD_HPM_RX_IDENTITY_SOP_SIZE 25u
#define AXD_HPM_CMD_INVALID_LE 0x444d4321u

#define AXD_HPM_INT_PLUG_EVENT 1u
#define AXD_HPM_INT_STATUS_UPDATE 8u
#define AXD_HPM_INT_POWER_STATUS_UPDATE 9u
#define AXD_HPM_INT_DATA_STATUS_UPDATE 10u

#define AXD_HPM_STATUS_PLUG_PRESENT (1u << 0)
#define AXD_HPM_STATUS_UPSIDE_DOWN (1u << 4)
#define AXD_HPM_STATUS_HOST (1u << 6)
#define AXD_HPM_DATA_USB3 (1u << 5)
#define AXD_HPM_DATA_DEVICE (1u << 7)
#define AXD_HPM_DATA_DP_CONNECTION (1u << 8)
#define AXD_HPM_DATA_DP_PIN_SHIFT 10u
#define AXD_HPM_DATA_DP_PIN_MASK 0x3u
#define AXD_HPM_DATA_HPD_IRQ (1u << 14)
#define AXD_HPM_DATA_HPD_LEVEL (1u << 15)
#define AXD_HPM_DATA_TBT_CONNECTION (1u << 16)
#define AXD_HPM_DATA_USB4_CONNECTION (1u << 23)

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

/* Bit positions of one controller family (all < 32, IRQ bits < width*8). */
typedef struct AXD_HPM_PROFILE {
  uint8_t IrqWidth;
  uint8_t StatusPlug;
  uint8_t StatusFlipped;
  uint8_t DataUsb3;
  uint8_t DataDp;
  uint8_t DataPinShift; /* two bits */
  uint8_t DataHpdIrq;
  uint8_t DataHpdLevel;
  uint8_t DataThunderbolt;
  uint8_t DataUsb4;
  uint8_t IntPlug;
  uint8_t IntStatus;
  uint8_t IntPowerStatus;
  uint8_t IntDataStatus;
  uint8_t StatusHost;   /* our data role is host */
  uint8_t DataDevice;   /* our USB data role is device */
} AXD_HPM_PROFILE;

/* CD321x (Apple "usbc,cd3217", hpm-class-type 10): the AXD_HPM_* values above. */
extern const AXD_HPM_PROFILE AxdHpmProfileCd321x;

/* Port state decoded from STATUS and DATA_STATUS. */
typedef struct AXD_HPM_PORT_STATUS {
  bool PlugPresent;
  bool Flipped;
  bool Usb3;
  bool Dp;
  uint8_t PinLetter; /* 'A'..'F', 0 when no DP or an undefined encoding */
  bool HpdLevel;
  bool HpdIrq;
  bool Thunderbolt;
  bool Usb4;
  bool WeAreHost; /* for USB data */
} AXD_HPM_PORT_STATUS;

void AxdHpmDecodeStatus(const AXD_HPM_PROFILE *profile, uint32_t status,
                        uint32_t dataStatus, AXD_HPM_PORT_STATUS *out);

/* Normalized events (axd_altmode.h AXD_EVENT) implied by the change from
 * `prev` to `cur`, in delivery order.  Returns the number written (<= max). */
struct AXD_EVENT;
uint32_t AxdHpmStatusToEvents(const AXD_HPM_PORT_STATUS *prev,
                              const AXD_HPM_PORT_STATUS *cur, uint8_t port,
                              struct AXD_EVENT *events, uint32_t max);

#endif
