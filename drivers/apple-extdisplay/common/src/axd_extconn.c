/* SPDX-License-Identifier: MIT */
#include "axd_extconn.h"

static void ClearSink(AXD_EXTCONN *c) {
  uint32_t i;
  c->EdidLength = 0;
  for (i = 0; i < AXD_EXTCONN_EDID_MAX; i++)
    c->Edid[i] = 0;
  c->ModeCount = 0;
  c->ActiveMode = AXD_EXTCONN_NO_MODE;
}

static void Event(AXD_EXTCONN *c, AXD_EXTCONN_STATE state) {
  c->State = state;
  c->EventSeq++;
  c->PendingIrq |= AXD_IRQ_HOTPLUG;
}

static bool ModeValid(const AXD_EXTCONN_MODE *m) {
  return m->Width != 0 && m->Height != 0 && m->RefreshMilliHz != 0 &&
         m->HTotal >= m->Width && m->VTotal >= m->Height;
}

static bool InitCommon(AXD_EXTCONN *c, uint32_t index, uint32_t count,
                       uint32_t connector) {
  if (c == NULL || count == 0 || count > AXD_EXTCONN_MAX_INSTANCES ||
      index >= count || connector == 0)
    return false;
  c->Index = index;
  c->Count = count;
  c->Connector = connector;
  c->Fixed = false;
  c->State = AxdConnDisconnected;
  c->Link = 0;
  c->EventSeq = 0;
  c->SettleSeq = 0;
  c->ModeListSeq = 0;
  c->ModeSelect = 0;
  c->ExpectSeq = 0;
  c->Result = AxdConnOk;
  c->OperationPending = false;
  c->PendingIrq = 0;
  ClearSink(c);
  return true;
}

bool AxdExtConnInit(AXD_EXTCONN *c, uint32_t index, uint32_t count,
                    uint32_t connector) {
  return InitCommon(c, index, count, connector);
}

static bool Publish(AXD_EXTCONN *c, const uint8_t *edid, size_t edidLength,
                    const AXD_EXTCONN_MODE *modes, uint32_t modeCount) {
  uint32_t i;

  if (edidLength > AXD_EXTCONN_EDID_MAX || edidLength % 128u != 0 ||
      (edidLength != 0 && edid == NULL) || modeCount == 0 ||
      modeCount > AXD_EXTCONN_MAX_MODES || modes == NULL)
    return false;
  for (i = 0; i < modeCount; i++)
    if (!ModeValid(&modes[i]))
      return false;
  for (i = 0; i < edidLength; i++)
    c->Edid[i] = edid[i];
  c->EdidLength = (uint32_t)edidLength;
  for (i = 0; i < modeCount; i++)
    c->Modes[i] = modes[i];
  c->ModeCount = modeCount;
  return true;
}

bool AxdExtConnInitFixed(AXD_EXTCONN *c, uint32_t index, uint32_t count,
                         const AXD_EXTCONN_MODE *mode, const uint8_t *edid,
                         size_t edidLength) {
  if (!InitCommon(c, index, count, AXD_EXTCONN_CONNECTOR_INTERNAL) ||
      !Publish(c, edid, edidLength, mode, 1))
    return false;
  c->Fixed = true;
  c->State = AxdConnConnected;
  c->EventSeq = 1;
  c->ModeListSeq = 1;
  c->ActiveMode = 0;
  return true;
}

bool AxdExtConnLinkPending(AXD_EXTCONN *c, uint32_t port, uint32_t pin,
                           uint32_t lanes, uint32_t rateCode) {
  if (c == NULL || c->Fixed)
    return false;
  ClearSink(c);
  c->Link = (port & 0xffu) | ((pin & 0xffu) << 8) | ((lanes & 0xffu) << 16) |
            ((rateCode & 0xffu) << 24);
  Event(c, AxdConnLinkPending);
  return true;
}

bool AxdExtConnLinkUp(AXD_EXTCONN *c, const uint8_t *edid, size_t edidLength,
                      const AXD_EXTCONN_MODE *modes, uint32_t modeCount) {
  if (c == NULL || c->Fixed || c->State != AxdConnLinkPending ||
      !Publish(c, edid, edidLength, modes, modeCount))
    return false;
  Event(c, AxdConnConnected);
  c->ModeListSeq = c->EventSeq;
  return true;
}

bool AxdExtConnLinkFailed(AXD_EXTCONN *c) {
  if (c == NULL || c->Fixed || c->State == AxdConnDisconnected)
    return false;
  ClearSink(c);
  Event(c, AxdConnLinkFailed);
  return true;
}

bool AxdExtConnDisconnected(AXD_EXTCONN *c) {
  if (c == NULL || c->Fixed)
    return false;
  if (c->State == AxdConnDisconnected)
    return true;
  ClearSink(c);
  c->Link = 0;
  Event(c, AxdConnDisconnected);
  return true;
}

void AxdExtConnActionDone(AXD_EXTCONN *c, AXD_EXTCONN_ACTION action, bool ok,
                          uint32_t mode) {
  if (c == NULL || !c->OperationPending)
    return;
  c->OperationPending = false;
  if (ok && action == AxdConnActSetMode && mode < c->ModeCount) {
    c->ActiveMode = mode;
    c->Result = AxdConnOk;
  } else {
    c->Result = AxdConnLinkDown;
  }
  /* Settled either way, so a bounded CommitVidPn wait always ends. */
  c->SettleSeq++;
  c->PendingIrq |= AXD_IRQ_MODE_SETTLED;
}

void AxdExtConnGuestReset(AXD_EXTCONN *c) {
  if (c == NULL)
    return;
  c->ModeSelect = 0;
  c->ExpectSeq = 0;
  c->Result = AxdConnOk;
  c->EventSeq++;
  c->PendingIrq |= AXD_IRQ_HOTPLUG;
}

uint32_t AxdExtConnTakeIrq(AXD_EXTCONN *c) {
  uint32_t pending;
  if (c == NULL)
    return 0;
  pending = c->PendingIrq;
  c->PendingIrq = 0;
  return pending;
}

static uint32_t ModeField(const AXD_EXTCONN_MODE *m, uint32_t field) {
  switch (field) {
  case AXD_EXTCONN_MODE_WIDTH:
    return m->Width;
  case AXD_EXTCONN_MODE_HEIGHT:
    return m->Height;
  case AXD_EXTCONN_MODE_REFRESH_MHZ:
    return m->RefreshMilliHz;
  case AXD_EXTCONN_MODE_PIXEL_CLOCK_KHZ:
    return m->PixelClockKHz;
  case AXD_EXTCONN_MODE_FLAGS:
    return m->Flags;
  case AXD_EXTCONN_MODE_DCP_ID:
    return m->DcpId;
  case AXD_EXTCONN_MODE_TOTALS:
    return (uint32_t)m->HTotal | ((uint32_t)m->VTotal << 16);
  case AXD_EXTCONN_MODE_COLOR:
    return (uint32_t)m->ColorId | ((uint32_t)m->Bpc << 16);
  default:
    return 0;
  }
}

bool AxdExtConnRead(const AXD_EXTCONN *c, uint32_t offset, uint32_t *value) {
  uint32_t v = 0;

  if (c == NULL || value == NULL || (offset & 3u) != 0 ||
      offset < AXD_EXTCONN_BASE || offset >= AXD_EXTCONN_END)
    return false;
  if (offset >= AXD_EXTCONN_EDID_WINDOW) {
    uint32_t i = offset - AXD_EXTCONN_EDID_WINDOW;
    if (i + 4u <= c->EdidLength)
      v = (uint32_t)c->Edid[i] | ((uint32_t)c->Edid[i + 1] << 8) |
          ((uint32_t)c->Edid[i + 2] << 16) | ((uint32_t)c->Edid[i + 3] << 24);
    *value = v;
    return true;
  }
  if (offset >= AXD_EXTCONN_REG_MODE_RECORD &&
      offset < AXD_EXTCONN_REG_MODE_RECORD + AXD_EXTCONN_MODE_RECORD_SIZE) {
    if (c->ModeSelect < c->ModeCount)
      v = ModeField(&c->Modes[c->ModeSelect],
                    offset - AXD_EXTCONN_REG_MODE_RECORD);
    *value = v;
    return true;
  }
  switch (offset) {
  case AXD_EXTCONN_REG_MAGIC:
    v = AXD_EXTCONN_MAGIC;
    break;
  case AXD_EXTCONN_REG_VERSION:
    v = AXD_EXTCONN_VERSION;
    break;
  case AXD_EXTCONN_REG_STATE:
    v = (uint32_t)c->State;
    break;
  case AXD_EXTCONN_REG_LINK:
    v = c->Link;
    break;
  case AXD_EXTCONN_REG_EVENT_SEQ:
    v = c->EventSeq;
    break;
  case AXD_EXTCONN_REG_EDID_LENGTH:
    v = c->EdidLength;
    break;
  case AXD_EXTCONN_REG_MODE_COUNT:
    v = c->ModeCount;
    break;
  case AXD_EXTCONN_REG_MODE_LIST_SEQ:
    v = c->ModeListSeq;
    break;
  case AXD_EXTCONN_REG_MODE_SELECT:
    v = c->ModeSelect;
    break;
  case AXD_EXTCONN_REG_ACTIVE_MODE:
    v = c->ActiveMode;
    break;
  case AXD_EXTCONN_REG_EXPECT_SEQ:
    v = c->ExpectSeq;
    break;
  case AXD_EXTCONN_REG_RESULT:
    v = c->Result;
    break;
  case AXD_EXTCONN_REG_COMMAND:
    return false; /* write-only */
  case AXD_EXTCONN_REG_INSTANCE:
    v = (c->Index & 0xffu) | ((c->Count & 0xffu) << 8);
    break;
  case AXD_EXTCONN_REG_CONNECTOR:
    v = c->Connector;
    break;
  case AXD_EXTCONN_REG_SETTLE_SEQ:
    v = c->SettleSeq;
    break;
  case AXD_EXTCONN_REG_FLAGS:
    v = c->Fixed ? 0u : AXD_EXTCONN_FLAG_HOTPLUG;
    break;
  default:
    v = 0; /* reserved space reads as zero */
    break;
  }
  *value = v;
  return true;
}

bool AxdExtConnWrite(AXD_EXTCONN *c, uint32_t offset, uint32_t value,
                     AXD_EXTCONN_ACTION *action, uint32_t *actionMode) {
  if (c == NULL || action == NULL || actionMode == NULL || (offset & 3u) != 0)
    return false;
  *action = AxdConnActNone;
  *actionMode = 0;
  switch (offset) {
  case AXD_EXTCONN_REG_MODE_SELECT:
    c->ModeSelect = value;
    return true;
  case AXD_EXTCONN_REG_EXPECT_SEQ:
    c->ExpectSeq = value;
    return true;
  case AXD_EXTCONN_REG_COMMAND:
    break;
  default:
    return false; /* everything else is read-only */
  }

  if (value != AXD_EXTCONN_CMD_SET_MODE) {
    c->Result = AxdConnInvalidCommand;
    return true;
  }
  if (c->OperationPending) {
    c->Result = AxdConnBusy;
  } else if (c->Fixed) {
    c->Result = AxdConnFixed;
  } else if (c->State == AxdConnLinkFailed) {
    c->Result = AxdConnLinkDown;
  } else if (c->State != AxdConnConnected) {
    c->Result = AxdConnNoSink;
  } else if (c->ExpectSeq != c->ModeListSeq) {
    c->Result = AxdConnModeStale;
  } else if (c->ModeSelect >= c->ModeCount) {
    c->Result = AxdConnModeIndex;
  } else {
    c->OperationPending = true;
    c->Result = AxdConnOk;
    *action = AxdConnActSetMode;
    *actionMode = c->ModeSelect;
  }
  return true;
}
