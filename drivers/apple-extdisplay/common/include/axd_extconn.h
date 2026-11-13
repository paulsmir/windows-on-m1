/* SPDX-License-Identifier: MIT */
/*
 * External-display connector block of the scan-out broker extension
 * (architect decision D2; spec docs/drivers/tb-extdisplay/BROKER_EXT_ABI.md).
 *
 * The external pipe is a second broker instance: its present block
 * (offsets 0x000-0x1ff) is the existing scan-out broker register layout
 * bound to dcpext; this file models the connector block that follows it
 * (0x200-0x7ff): link state, hot-plug events, EDID and the mode list, and
 * the two connector commands.  The model is pure: m1n1 feeds it link
 * results and the DCP's EDID/modes, the guest reads/writes registers.
 */
#ifndef AXD_EXTCONN_H
#define AXD_EXTCONN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AXD_EXTCONN_MAGIC 0x43445841u /* "AXDC" */
#define AXD_EXTCONN_VERSION 1u

/* Register offsets inside the external broker window. */
#define AXD_EXTCONN_BASE 0x200u
#define AXD_EXTCONN_REG_MAGIC 0x200u
#define AXD_EXTCONN_REG_VERSION 0x204u
#define AXD_EXTCONN_REG_STATE 0x208u
#define AXD_EXTCONN_REG_LINK 0x20cu     /* port | pin << 8 | lanes << 16 | rate << 24 */
#define AXD_EXTCONN_REG_EVENT_SEQ 0x210u
#define AXD_EXTCONN_REG_EDID_LENGTH 0x214u
#define AXD_EXTCONN_REG_MODE_COUNT 0x218u
#define AXD_EXTCONN_REG_MODE_LIST_SEQ 0x21cu
#define AXD_EXTCONN_REG_MODE_SELECT 0x220u /* rw */
#define AXD_EXTCONN_REG_ACTIVE_MODE 0x224u
#define AXD_EXTCONN_REG_MODE_RECORD 0x228u /* 32 bytes, record of MODE_SELECT */
#define AXD_EXTCONN_REG_EXPECT_SEQ 0x248u  /* rw: list seq the guest chose from */
#define AXD_EXTCONN_REG_RESULT 0x24cu
#define AXD_EXTCONN_REG_COMMAND 0x250u     /* wo */
#define AXD_EXTCONN_EDID_WINDOW 0x400u
#define AXD_EXTCONN_EDID_MAX 1024u
#define AXD_EXTCONN_END 0x800u

#define AXD_EXTCONN_MAX_MODES 32u
#define AXD_EXTCONN_MODE_RECORD_SIZE 32u
#define AXD_EXTCONN_NO_MODE 0xffffffffu

/* Mode record fields (offsets inside MODE_RECORD). */
#define AXD_EXTCONN_MODE_WIDTH 0x00u
#define AXD_EXTCONN_MODE_HEIGHT 0x04u
#define AXD_EXTCONN_MODE_REFRESH_MHZ 0x08u
#define AXD_EXTCONN_MODE_PIXEL_CLOCK_KHZ 0x0cu
#define AXD_EXTCONN_MODE_FLAGS 0x10u
#define AXD_EXTCONN_MODE_DCP_ID 0x14u
#define AXD_EXTCONN_MODE_FLAG_PREFERRED (1u << 0)

/* Commands and results use ranges disjoint from the panel broker's
 * (commands 0-5, results 0-24 and whatever brightness/power add). */
#define AXD_EXTCONN_CMD_SET_MODE 0x10u
#define AXD_EXTCONN_CMD_BLANK 0x11u

typedef enum AXD_EXTCONN_STATE {
  AxdConnDisconnected = 0,
  AxdConnLinkPending = 1,
  AxdConnConnected = 2,
  AxdConnLinkFailed = 3,
} AXD_EXTCONN_STATE;

typedef enum AXD_EXTCONN_RESULT {
  AxdConnOk = 0,
  AxdConnNoSink = 0x40,
  AxdConnModeIndex = 0x41,
  AxdConnModeStale = 0x42,
  AxdConnLinkDown = 0x43,
  AxdConnInvalidCommand = 0x44,
  AxdConnBusy = 0x45,
} AXD_EXTCONN_RESULT;

typedef struct AXD_EXTCONN_MODE {
  uint32_t Width;
  uint32_t Height;
  uint32_t RefreshMilliHz;
  uint32_t PixelClockKHz;
  uint32_t Flags;
  uint32_t DcpId;
} AXD_EXTCONN_MODE;

/* What m1n1 must do after a guest command. */
typedef enum AXD_EXTCONN_ACTION {
  AxdConnActNone = 0,
  AxdConnActSetMode, /* program DcpId of Modes[ActionMode] on dcpext */
  AxdConnActBlank,   /* swap with no layers, keep the link */
} AXD_EXTCONN_ACTION;

typedef struct AXD_EXTCONN {
  AXD_EXTCONN_STATE State;
  uint32_t Link;
  uint32_t EventSeq;
  uint32_t ModeListSeq;
  uint32_t ModeCount;
  AXD_EXTCONN_MODE Modes[AXD_EXTCONN_MAX_MODES];
  uint32_t ModeSelect;
  uint32_t ActiveMode;
  uint32_t ExpectSeq;
  uint32_t Result;
  uint32_t EdidLength;
  uint8_t Edid[AXD_EXTCONN_EDID_MAX];
  bool OperationPending; /* m1n1 has not completed the last action */
  bool HotplugIrq;       /* edge for the instance's IRQ_STATUS */
} AXD_EXTCONN;

void AxdExtConnInit(AXD_EXTCONN *c);

/* m1n1 side (from the alt-mode policy and the DCP). */
void AxdExtConnLinkPending(AXD_EXTCONN *c, uint32_t port, uint32_t pin,
                           uint32_t lanes, uint32_t rateCode);
bool AxdExtConnLinkUp(AXD_EXTCONN *c, const uint8_t *edid, size_t edidLength,
                      const AXD_EXTCONN_MODE *modes, uint32_t modeCount);
void AxdExtConnLinkFailed(AXD_EXTCONN *c);
void AxdExtConnDisconnected(AXD_EXTCONN *c);
/* m1n1 finished the action of the last command (ok or not). */
void AxdExtConnActionDone(AXD_EXTCONN *c, AXD_EXTCONN_ACTION action, bool ok,
                          uint32_t mode);
/* The guest restarted: the link and mode stay, guest-written state resets. */
void AxdExtConnGuestReset(AXD_EXTCONN *c);
bool AxdExtConnTakeHotplugIrq(AXD_EXTCONN *c);

/* Guest side: 32-bit accesses inside [AXD_EXTCONN_BASE, AXD_EXTCONN_END).
 * Returns false for an access the window refuses (offset, alignment,
 * read-only).  A COMMAND write may return an action for m1n1. */
bool AxdExtConnRead(const AXD_EXTCONN *c, uint32_t offset, uint32_t *value);
bool AxdExtConnWrite(AXD_EXTCONN *c, uint32_t offset, uint32_t value,
                     AXD_EXTCONN_ACTION *action, uint32_t *actionMode);

#endif
