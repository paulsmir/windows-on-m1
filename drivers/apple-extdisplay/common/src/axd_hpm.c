/* SPDX-License-Identifier: MIT */
#include "axd_hpm.h"

/* "!CMD" as bytes in register order and the byte-reversed form m1n1 compares
 * against (m1n1 tps6598x.c TPS_CMD_INVALID read as little-endian u32).  Which
 * one the J313 controller returns is not yet observed (DESIGN.md U1c); both
 * are failures, so accepting either cannot turn an error into success. */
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
