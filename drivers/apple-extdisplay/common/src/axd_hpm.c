/* SPDX-License-Identifier: MIT */
#include "axd_hpm.h"
#include "axd_altmode.h"

/* "!CMD" in register byte order is the controller's answer to an unknown
 * command (Linux tipd INVALID_CMD == 0x444d4321 read little-endian).  m1n1
 * compares against the byte-reversed value; that form is treated as a
 * failure too, which cannot turn an error into success. */
static const uint8_t kInvalid[4] = {'!', 'C', 'M', 'D'};
static const uint8_t kInvalidReversed[4] = {'D', 'M', 'C', '!'};

static bool Equal4(const uint8_t *a, const uint8_t *b) {
  return a[0] == b[0] && a[1] == b[1] && a[2] == b[2] && a[3] == b[3];
}

bool AxdHpmCmdIsTerminal(AXD_HPM_CMD_STATE state) {
  return state == AxdHpmCmdDone || state == AxdHpmCmdFailedInvalid ||
         state == AxdHpmCmdFailedUnexpected ||
         state == AxdHpmCmdFailedTimeout || state == AxdHpmCmdFailedIo;
}

AXD_HPM_STATUS AxdHpmCmdStart(AXD_HPM_CMD *cmd, const char command[4],
                              const uint8_t *input, size_t inputLength,
                              size_t outputLength, uint32_t maxPolls) {
  size_t i;

  if (cmd == NULL || command == NULL || inputLength > AXD_HPM_MAX_DATA ||
      outputLength > AXD_HPM_MAX_DATA || maxPolls == 0 ||
      (inputLength != 0 && input == NULL))
    return AxdHpmInvalidParameter;
  if (cmd->State != AxdHpmCmdIdle && !AxdHpmCmdIsTerminal(cmd->State))
    return AxdHpmBusy;
  for (i = 0; i < 4; i++) {
    /* A 4CC is printable ASCII; zero would read back as "done". */
    if ((uint8_t)command[i] < 0x20 || (uint8_t)command[i] > 0x7e)
      return AxdHpmInvalidParameter;
    cmd->Command[i] = (uint8_t)command[i];
  }
  for (i = 0; i < AXD_HPM_MAX_DATA; i++) {
    cmd->Input[i] = i < inputLength ? input[i] : 0;
    cmd->Output[i] = 0;
  }
  cmd->InputLength = (uint8_t)inputLength;
  cmd->OutputLength = (uint8_t)outputLength;
  cmd->Polls = 0;
  cmd->MaxPolls = maxPolls;
  cmd->LastCmd1 = 0;
  cmd->State = inputLength ? AxdHpmCmdWriteData : AxdHpmCmdWriteCommand;
  return AxdHpmOk;
}

bool AxdHpmCmdNext(const AXD_HPM_CMD *cmd, AXD_HPM_IO *io) {
  if (cmd == NULL || io == NULL)
    return false;
  io->Kind = AxdHpmIoNone;
  io->Register = 0;
  io->Length = 0;
  io->WriteData = NULL;
  io->DelayUs = 0;
  switch (cmd->State) {
  case AxdHpmCmdWriteData:
    io->Kind = AxdHpmIoWrite;
    io->Register = AXD_HPM_REG_DATA1;
    io->Length = cmd->InputLength;
    io->WriteData = cmd->Input;
    return true;
  case AxdHpmCmdWriteCommand:
    io->Kind = AxdHpmIoWrite;
    io->Register = AXD_HPM_REG_CMD1;
    io->Length = 4;
    io->WriteData = cmd->Command;
    return true;
  case AxdHpmCmdPoll:
    io->Kind = AxdHpmIoRead;
    io->Register = AXD_HPM_REG_CMD1;
    io->Length = 4;
    return true;
  case AxdHpmCmdPollDelay:
    io->Kind = AxdHpmIoDelay;
    io->DelayUs = AXD_HPM_POLL_DELAY_US;
    return true;
  case AxdHpmCmdReadData:
    io->Kind = AxdHpmIoRead;
    io->Register = AXD_HPM_REG_DATA1;
    io->Length = cmd->OutputLength;
    return true;
  default:
    return false;
  }
}

void AxdHpmCmdComplete(AXD_HPM_CMD *cmd, bool ioOk, const uint8_t *data,
                       size_t length) {
  size_t i;

  if (cmd == NULL || AxdHpmCmdIsTerminal(cmd->State) ||
      cmd->State == AxdHpmCmdIdle)
    return;
  if (!ioOk) {
    cmd->State = AxdHpmCmdFailedIo;
    return;
  }
  switch (cmd->State) {
  case AxdHpmCmdWriteData:
    cmd->State = AxdHpmCmdWriteCommand;
    return;
  case AxdHpmCmdWriteCommand:
    cmd->State = AxdHpmCmdPoll;
    return;
  case AxdHpmCmdPoll:
    if (data == NULL || length != 4) {
      cmd->State = AxdHpmCmdFailedIo;
      return;
    }
    cmd->Polls++;
    cmd->LastCmd1 = (uint32_t)data[0] | ((uint32_t)data[1] << 8) |
                    ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
    if (cmd->LastCmd1 == 0) {
      cmd->State =
          cmd->OutputLength ? AxdHpmCmdReadData : AxdHpmCmdDone;
    } else if (Equal4(data, kInvalid) || Equal4(data, kInvalidReversed)) {
      cmd->State = AxdHpmCmdFailedInvalid;
    } else if (!Equal4(data, cmd->Command)) {
      cmd->State = AxdHpmCmdFailedUnexpected;
    } else if (cmd->Polls >= cmd->MaxPolls) {
      cmd->State = AxdHpmCmdFailedTimeout;
    } else {
      cmd->State = AxdHpmCmdPollDelay;
    }
    return;
  case AxdHpmCmdPollDelay:
    cmd->State = AxdHpmCmdPoll;
    return;
  case AxdHpmCmdReadData:
    if (data == NULL || length != cmd->OutputLength) {
      cmd->State = AxdHpmCmdFailedIo;
      return;
    }
    for (i = 0; i < length; i++)
      cmd->Output[i] = data[i];
    cmd->State = AxdHpmCmdDone;
    return;
  default:
    return;
  }
}

bool AxdHpmIrqTest(const uint8_t bitmap[AXD_HPM_IRQ_WIDTH], uint32_t bit) {
  if (bitmap == NULL || bit >= AXD_HPM_IRQ_BITS)
    return false;
  return (bitmap[bit / 8u] >> (bit % 8u)) & 1u;
}

void AxdHpmIrqSet(uint8_t bitmap[AXD_HPM_IRQ_WIDTH], uint32_t bit) {
  if (bitmap == NULL || bit >= AXD_HPM_IRQ_BITS)
    return;
  bitmap[bit / 8u] = (uint8_t)(bitmap[bit / 8u] | (1u << (bit % 8u)));
}

bool AxdHpmIrqPending(const uint8_t event[AXD_HPM_IRQ_WIDTH],
                      const uint8_t mask[AXD_HPM_IRQ_WIDTH],
                      uint8_t pending[AXD_HPM_IRQ_WIDTH]) {
  uint32_t i;
  bool any = false;

  if (event == NULL || mask == NULL || pending == NULL)
    return false;
  for (i = 0; i < AXD_HPM_IRQ_WIDTH; i++) {
    pending[i] = (uint8_t)(event[i] & mask[i]);
    any = any || pending[i] != 0;
  }
  return any;
}

const AXD_HPM_PROFILE AxdHpmProfileCd321x = {
    AXD_HPM_IRQ_WIDTH,
    0,  /* AXD_HPM_STATUS_PLUG_PRESENT */
    4,  /* AXD_HPM_STATUS_UPSIDE_DOWN */
    5,  /* AXD_HPM_DATA_USB3 */
    8,  /* AXD_HPM_DATA_DP_CONNECTION */
    AXD_HPM_DATA_DP_PIN_SHIFT,
    14, /* AXD_HPM_DATA_HPD_IRQ */
    15, /* AXD_HPM_DATA_HPD_LEVEL */
    16, /* AXD_HPM_DATA_TBT_CONNECTION */
    23, /* AXD_HPM_DATA_USB4_CONNECTION */
    AXD_HPM_INT_PLUG_EVENT,
    AXD_HPM_INT_STATUS_UPDATE,
    AXD_HPM_INT_POWER_STATUS_UPDATE,
    AXD_HPM_INT_DATA_STATUS_UPDATE,
    6, /* AXD_HPM_STATUS_HOST */
    7, /* AXD_HPM_DATA_DEVICE */
};

static bool Bit(uint32_t value, uint8_t bit) {
  return bit < 32u && ((value >> bit) & 1u) != 0;
}

void AxdHpmDecodeStatus(const AXD_HPM_PROFILE *profile, uint32_t status,
                        uint32_t dataStatus, AXD_HPM_PORT_STATUS *out) {
  /* DP spec pin assignment = (pin field << 1) | USB3 (TPS family). */
  static const uint8_t kPin[8] = {'E', 'F', 'C', 'D', 'A', 0, 'B', 0};
  uint32_t spec;

  if (out == NULL)
    return;
  if (profile == NULL || profile->DataPinShift > 30u) {
    out->PlugPresent = out->Flipped = out->Usb3 = out->Dp = false;
    out->HpdLevel = out->HpdIrq = out->Thunderbolt = out->Usb4 = false;
    out->WeAreHost = false;
    out->PinLetter = 0;
    return;
  }
  out->PlugPresent = Bit(status, profile->StatusPlug);
  out->Flipped = Bit(status, profile->StatusFlipped);
  out->Usb3 = Bit(dataStatus, profile->DataUsb3);
  out->Dp = Bit(dataStatus, profile->DataDp);
  spec = (((dataStatus >> profile->DataPinShift) & AXD_HPM_DATA_DP_PIN_MASK)
          << 1) |
         (out->Usb3 ? 1u : 0u);
  out->PinLetter = out->Dp ? kPin[spec] : 0;
  out->HpdLevel = out->Dp && Bit(dataStatus, profile->DataHpdLevel);
  out->HpdIrq = out->Dp && Bit(dataStatus, profile->DataHpdIrq);
  out->Thunderbolt = Bit(dataStatus, profile->DataThunderbolt);
  out->Usb4 = Bit(dataStatus, profile->DataUsb4);
  out->WeAreHost = Bit(status, profile->StatusHost) &&
                   !Bit(dataStatus, profile->DataDevice);
}

static uint32_t Push(AXD_EVENT *events, uint32_t n, uint32_t max,
                     AXD_EVENT_KIND kind, uint8_t port, uint32_t a,
                     uint32_t b) {
  if (n < max) {
    events[n].Kind = kind;
    events[n].Port = port;
    events[n].A = a;
    events[n].B = b;
  }
  return n + 1;
}

uint32_t AxdHpmStatusToEvents(const AXD_HPM_PORT_STATUS *prev,
                              const AXD_HPM_PORT_STATUS *cur, uint8_t port,
                              AXD_EVENT *events, uint32_t max) {
  uint32_t n = 0;
  bool prevDp, curDp, prevHpd;

  if (prev == NULL || cur == NULL || (events == NULL && max != 0))
    return 0;
  if (prev->PlugPresent && !cur->PlugPresent) {
    n = Push(events, n, max, AxdEvDetach, port, 0, 0);
    return n <= max ? n : max;
  }
  if (!cur->PlugPresent)
    return 0;
  if (!prev->PlugPresent)
    n = Push(events, n, max, AxdEvAttach, port, cur->Flipped, cur->Usb3);

  /* DP counts only with a pin assignment the policy can act on. */
  prevDp = prev->PlugPresent && prev->Dp && prev->PinLetter != 0;
  curDp = cur->Dp && cur->PinLetter != 0;
  prevHpd = prevDp && prev->HpdLevel;
  if (prevDp && (!curDp || cur->PinLetter != prev->PinLetter)) {
    n = Push(events, n, max, AxdEvDpExit, port, 0, 0);
    prevHpd = false;
  }
  if (curDp && (!prevDp || cur->PinLetter != prev->PinLetter))
    n = Push(events, n, max, AxdEvDpConfigure, port, cur->PinLetter, 0);
  if (curDp) {
    if (cur->HpdLevel != prevHpd)
      n = Push(events, n, max, AxdEvHpd, port, cur->HpdLevel, 0);
    if (cur->HpdLevel && cur->HpdIrq)
      n = Push(events, n, max, AxdEvHpd, port, 1, 1);
  }
  return n <= max ? n : max;
}
