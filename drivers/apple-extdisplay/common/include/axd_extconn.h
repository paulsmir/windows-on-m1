/* SPDX-License-Identifier: MIT */
/*
 * Connector block of a scan-out broker display instance (ABI v2,
 * docs/drivers/tb-extdisplay/BROKER_EXT_ABI.md).
 *
 * Every display - the built-in panel and each external pipe - is one
 * instance page with the same layout: present block 0x000-0x1ff (the panel
 * broker's register layout), connector block 0x200-0x3ff (this model) and
 * the EDID window 0x400-0x7ff.  The number of instances is data (broker
 * capability field and generated ACPI), never structure: nothing here
 * assumes one external connector or a fixed port-to-pipe mapping.
 *
 * The model is pure and stand-alone (stdint/stdbool/stddef only): m1n1
 * feeds it link results and the coprocessor's EDID/modes, the guest reads
 * and writes registers, and the KMD host tests run against it.
 */
#ifndef AXD_EXTCONN_H
#define AXD_EXTCONN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AXD_EXTCONN_MAGIC 0x43445841u /* "AXDC" */
#define AXD_EXTCONN_VERSION 2u

/* Register offsets inside an instance page. */
#define AXD_EXTCONN_BASE 0x200u
#define AXD_EXTCONN_REG_MAGIC 0x200u
#define AXD_EXTCONN_REG_VERSION 0x204u
#define AXD_EXTCONN_REG_STATE 0x208u
#define AXD_EXTCONN_REG_LINK 0x20cu /* port | pin << 8 | lanes << 16 | rate << 24 */
#define AXD_EXTCONN_REG_EVENT_SEQ 0x210u
#define AXD_EXTCONN_REG_EDID_LENGTH 0x214u
#define AXD_EXTCONN_REG_MODE_COUNT 0x218u
#define AXD_EXTCONN_REG_MODE_LIST_SEQ 0x21cu
#define AXD_EXTCONN_REG_MODE_SELECT 0x220u /* rw */
#define AXD_EXTCONN_REG_ACTIVE_MODE 0x224u
#define AXD_EXTCONN_REG_MODE_RECORD 0x228u /* 32 bytes, record of MODE_SELECT */
#define AXD_EXTCONN_REG_EXPECT_SEQ 0x248u  /* rw: list seq the guest chose from */
#define AXD_EXTCONN_REG_RESULT 0x24cu
#define AXD_EXTCONN_REG_COMMAND 0x250u   /* wo */
#define AXD_EXTCONN_REG_INSTANCE 0x254u  /* index | count << 8 */
#define AXD_EXTCONN_REG_CONNECTOR 0x258u /* AXD_EXTCONN_CONNECTOR_* */
#define AXD_EXTCONN_REG_SETTLE_SEQ 0x25cu /* bumps when ACTIVE_MODE settles */
#define AXD_EXTCONN_REG_FLAGS 0x260u     /* AXD_EXTCONN_FLAG_* */
#define AXD_EXTCONN_EDID_WINDOW 0x400u
#define AXD_EXTCONN_EDID_MAX 1024u
#define AXD_EXTCONN_END 0x800u

#define AXD_EXTCONN_MAX_MODES 32u
#define AXD_EXTCONN_MODE_RECORD_SIZE 32u
#define AXD_EXTCONN_NO_MODE 0xffffffffu
#define AXD_EXTCONN_MAX_INSTANCES 16u

/* Mode record fields (offsets inside MODE_RECORD). */
#define AXD_EXTCONN_MODE_WIDTH 0x00u
#define AXD_EXTCONN_MODE_HEIGHT 0x04u
#define AXD_EXTCONN_MODE_REFRESH_MHZ 0x08u
#define AXD_EXTCONN_MODE_PIXEL_CLOCK_KHZ 0x0cu
#define AXD_EXTCONN_MODE_FLAGS 0x10u
#define AXD_EXTCONN_MODE_DCP_ID 0x14u
#define AXD_EXTCONN_MODE_TOTALS 0x18u /* HTotal | VTotal << 16 */
#define AXD_EXTCONN_MODE_COLOR 0x1cu  /* ColorId | bpc << 16 */
#define AXD_EXTCONN_MODE_FLAG_PREFERRED (1u << 0)

/* Connector type: data for the KMD's child descriptor. */
#define AXD_EXTCONN_CONNECTOR_INTERNAL 1u     /* built-in panel */
#define AXD_EXTCONN_CONNECTOR_DISPLAYPORT 2u  /* DP (alt mode, incl. DP-to-HDMI docks) */
#define AXD_EXTCONN_CONNECTOR_HDMI 3u         /* native HDMI port (later SoCs) */

#define AXD_EXTCONN_FLAG_HOTPLUG (1u << 0) /* connection can change at run time */

/* Interrupt causes in the instance's IRQ_STATUS (present block 0x14);
 * bits 0/1 are the panel broker's LATCHED/ERROR. */
#define AXD_IRQ_HOTPLUG (1u << 2)
#define AXD_IRQ_MODE_SETTLED (1u << 3)
#define AXD_IRQ_NO_SWAP (1u << 4) /* set with LATCHED when no swap happened */

/* Connector command and result codes (disjoint from the present block's). */
#define AXD_EXTCONN_CMD_SET_MODE 0x10u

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
  AxdConnFixed = 0x46, /* SET_MODE on a fixed-mode (panel) instance */
} AXD_EXTCONN_RESULT;

typedef struct AXD_EXTCONN_MODE {
  uint32_t Width;
  uint32_t Height;
  uint32_t RefreshMilliHz;
  uint32_t PixelClockKHz;
  uint32_t Flags;
  uint32_t DcpId;
  uint16_t HTotal;
  uint16_t VTotal;
  uint16_t ColorId;
  uint16_t Bpc;
} AXD_EXTCONN_MODE;

typedef enum AXD_EXTCONN_ACTION {
  AxdConnActNone = 0,
  AxdConnActSetMode, /* program DcpId of Modes[actionMode] on this instance */
} AXD_EXTCONN_ACTION;

typedef struct AXD_EXTCONN {
  uint32_t Index;
  uint32_t Count;
  uint32_t Connector;
  bool Fixed; /* panel: always connected, one mode, no hot-plug */
  AXD_EXTCONN_STATE State;
  uint32_t Link;
  uint32_t EventSeq;
  uint32_t SettleSeq;
  uint32_t ModeListSeq;
  uint32_t ModeCount;
  AXD_EXTCONN_MODE Modes[AXD_EXTCONN_MAX_MODES];
  uint32_t ModeSelect;
  uint32_t ActiveMode;
  uint32_t ExpectSeq;
  uint32_t Result;
  uint32_t EdidLength;
  uint8_t Edid[AXD_EXTCONN_EDID_MAX];
  bool OperationPending;
  uint32_t PendingIrq; /* AXD_IRQ_* causes not yet taken */
} AXD_EXTCONN;

/* A hot-pluggable instance (external pipe), initially disconnected. */
bool AxdExtConnInit(AXD_EXTCONN *c, uint32_t index, uint32_t count,
                    uint32_t connector);
/* A fixed instance (built-in panel): connected, one mode, EDID optional. */
bool AxdExtConnInitFixed(AXD_EXTCONN *c, uint32_t index, uint32_t count,
                         const AXD_EXTCONN_MODE *mode, const uint8_t *edid,
                         size_t edidLength);

/* m1n1 side (from the alt-mode policy and the coprocessor).  The link
 * calls are refused on a fixed instance. */
bool AxdExtConnLinkPending(AXD_EXTCONN *c, uint32_t port, uint32_t pin,
                           uint32_t lanes, uint32_t rateCode);
bool AxdExtConnLinkUp(AXD_EXTCONN *c, const uint8_t *edid, size_t edidLength,
                      const AXD_EXTCONN_MODE *modes, uint32_t modeCount);
bool AxdExtConnLinkFailed(AXD_EXTCONN *c);
bool AxdExtConnDisconnected(AXD_EXTCONN *c);
/* m1n1 finished the SET_MODE it was asked for (ok or not); ACTIVE_MODE
 * settles, SETTLE_SEQ bumps and AXD_IRQ_MODE_SETTLED is raised. */
void AxdExtConnActionDone(AXD_EXTCONN *c, AXD_EXTCONN_ACTION action, bool ok,
                          uint32_t mode);
/* The guest restarted: link and mode stay, guest-written state resets,
 * and a fresh hot-plug event is raised. */
void AxdExtConnGuestReset(AXD_EXTCONN *c);
/* Returns and clears the pending AXD_IRQ_* causes of this instance. */
uint32_t AxdExtConnTakeIrq(AXD_EXTCONN *c);

/* Guest side: 32-bit accesses inside [AXD_EXTCONN_BASE, AXD_EXTCONN_END). */
bool AxdExtConnRead(const AXD_EXTCONN *c, uint32_t offset, uint32_t *value);
bool AxdExtConnWrite(AXD_EXTCONN *c, uint32_t offset, uint32_t value,
                     AXD_EXTCONN_ACTION *action, uint32_t *actionMode);

#endif
