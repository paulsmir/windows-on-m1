/* SPDX-License-Identifier: MIT */
#include "dcp_hw.h"

#include <string.h>

/* ---- mailbox and CPU ----------------------------------------------------- */

#define CPU_CONTROL 0x44u
#define CPU_RUN 0x10u
#define MAILBOX 0x8000u
#define TO_IOP_CONTROL (MAILBOX + 0x110u)
#define TO_AP_CONTROL (MAILBOX + 0x114u)
#define CONTROL_FULL (1u << 16)
#define CONTROL_EMPTY (1u << 17)
#define TO_IOP_MESSAGE (MAILBOX + 0x800u)
#define TO_IOP_ENDPOINT (MAILBOX + 0x808u)
#define TO_AP_MESSAGE (MAILBOX + 0x830u)
#define TO_AP_ENDPOINT (MAILBOX + 0x838u)

bool DcpHwSend(const DCP_IO *io, uint8_t endpoint, uint64_t message) {
  if (io->Read32(io->Context, DcpBlockCpu, TO_IOP_CONTROL) & CONTROL_FULL)
    return false;
  DCP_BARRIER(); /* what the message points to is visible first */
  io->Write64(io->Context, DcpBlockCpu, TO_IOP_MESSAGE, message);
  /* The second write sends both. */
  io->Write64(io->Context, DcpBlockCpu, TO_IOP_ENDPOINT, endpoint);
  return true;
}

bool DcpHwReceive(const DCP_IO *io, uint8_t *endpoint, uint64_t *message) {
  if (io->Read32(io->Context, DcpBlockCpu, TO_AP_CONTROL) & CONTROL_EMPTY)
    return false;
  *message = io->Read64(io->Context, DcpBlockCpu, TO_AP_MESSAGE);
  /* The second read removes both. */
  *endpoint = (uint8_t)io->Read64(io->Context, DcpBlockCpu, TO_AP_ENDPOINT);
  DCP_BARRIER();
  return true;
}

bool DcpHwCpuRuns(const DCP_IO *io) {
  return (io->Read32(io->Context, DcpBlockCpu, CPU_CONTROL) & CPU_RUN) != 0;
}

void DcpHwHaltCpu(const DCP_IO *io) {
  io->Write32(io->Context, DcpBlockCpu, CPU_CONTROL,
              io->Read32(io->Context, DcpBlockCpu, CPU_CONTROL) & ~CPU_RUN);
}

DCP_STATUS DcpHwStartCpu(const DCP_IO *io) {
  uint32_t control = io->Read32(io->Context, DcpBlockCpu, CPU_CONTROL);

  if (control & CPU_RUN)
    return DcpInvalid; /* somebody else started it: reset first */
  DCP_BARRIER();
  io->Write32(io->Context, DcpBlockCpu, CPU_CONTROL, control | CPU_RUN);
  return DcpHwCpuRuns(io) ? DcpOk : DcpInvalid;
}

/* ---- DART, t8020 generation ----------------------------------------------- */

#define DART_COMMAND 0x20u
#define COMMAND_INVALIDATE (1u << 20)
#define COMMAND_BUSY (1u << 2)
#define DART_STREAMS 0x34u
#define DART_ERROR 0x40u
#define ERROR_FLAG (1u << 31)
#define ERROR_STREAM(status) ((status) >> 24 & 0xfu)
#define DART_ERROR_LOW 0x50u
#define DART_ERROR_HIGH 0x54u
#define DART_CONFIG 0x60u
#define CONFIG_LOCK (1u << 15)
#define DART_TCR(stream) (0x100u + 4u * (stream))
#define TCR_TRANSLATE (1u << 7)
#define TCR_BYPASS (1u << 8 | 1u << 12)
#define DART_TTBR(stream, i) (0x200u + 16u * (stream) + 4u * (i))
#define TTBR_VALID (1u << 31)
#define TTBR_SHIFT 12u
#define DART_ENABLED 0xfcu
#define INVALIDATE_TRIES 100u /* microseconds */

void DcpHwEnableStream(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream) {
  io->Write32(io->Context, dart, DART_ENABLED,
              io->Read32(io->Context, dart, DART_ENABLED) | 1u << stream);
}

void DcpHwReadDart(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream,
                   DCP_DART_STATE *state) {
  uint32_t tcr = io->Read32(io->Context, dart, DART_TCR(stream)), i;

  memset(state, 0, sizeof(*state));
  state->Locked =
      (io->Read32(io->Context, dart, DART_CONFIG) & CONFIG_LOCK) != 0;
  state->Translate = (tcr & TCR_TRANSLATE) != 0;
  state->Bypass = (tcr & TCR_BYPASS) != 0;
  for (i = 0; i < DCP_DART_MAX_ROOTS; i++) {
    uint32_t root = io->Read32(io->Context, dart, DART_TTBR(stream, i));

    state->RootValid[i] = (root & TTBR_VALID) != 0;
    if (state->RootValid[i])
      state->Root[i] = (uint64_t)(root & ~TTBR_VALID) << TTBR_SHIFT;
  }
}

DCP_STATUS DcpHwSetDart(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream,
                        const uint64_t *roots, uint32_t count) {
  uint32_t i;

  if (count == 0 || count > DCP_DART_MAX_ROOTS ||
      (io->Read32(io->Context, dart, DART_CONFIG) & CONFIG_LOCK) != 0)
    return DcpInvalid;
  for (i = 0; i < count; i++)
    if ((roots[i] & (DCP_DART_PAGE - 1u)) != 0 ||
        (roots[i] >> TTBR_SHIFT) >= TTBR_VALID)
      return DcpInvalid;
  DCP_BARRIER();
  DcpHwEnableStream(io, dart, stream);
  for (i = 0; i < DCP_DART_MAX_ROOTS; i++)
    io->Write32(io->Context, dart, DART_TTBR(stream, i),
                i < count && roots[i] != 0
                    ? TTBR_VALID | (uint32_t)(roots[i] >> TTBR_SHIFT)
                    : 0);
  io->Write32(io->Context, dart, DART_TCR(stream), TCR_TRANSLATE);
  if (io->Read32(io->Context, dart, DART_TCR(stream)) != TCR_TRANSLATE)
    return DcpInvalid;
  return DcpHwInvalidate(io, dart, stream) ? DcpOk : DcpInvalid;
}

DCP_STATUS DcpHwClearDart(const DCP_IO *io, DCP_BLOCK_KIND dart,
                          uint32_t stream) {
  uint32_t i;

  if ((io->Read32(io->Context, dart, DART_CONFIG) & CONFIG_LOCK) != 0)
    return DcpInvalid;
  /* Neither translation nor bypass: every access of the stream faults. */
  io->Write32(io->Context, dart, DART_TCR(stream), 0);
  if (io->Read32(io->Context, dart, DART_TCR(stream)) != 0)
    return DcpInvalid;
  for (i = 0; i < DCP_DART_MAX_ROOTS; i++)
    io->Write32(io->Context, dart, DART_TTBR(stream, i), 0);
  return DcpHwInvalidate(io, dart, stream) ? DcpOk : DcpInvalid;
}

bool DcpHwInvalidate(const DCP_IO *io, DCP_BLOCK_KIND dart, uint32_t stream) {
  uint32_t i;

  io->Write32(io->Context, dart, DART_STREAMS, 1u << stream);
  DCP_BARRIER(); /* the tables are visible before the command */
  io->Write32(io->Context, dart, DART_COMMAND, COMMAND_INVALIDATE);
  for (i = 0; i < INVALIDATE_TRIES; i++) {
    if ((io->Read32(io->Context, dart, DART_COMMAND) & COMMAND_BUSY) == 0)
      return true;
    io->Delay(io->Context, 1);
  }
  return false;
}

bool DcpHwTakeFault(const DCP_IO *io, DCP_BLOCK_KIND dart,
                    DCP_DART_FAULT *fault) {
  uint32_t status = io->Read32(io->Context, dart, DART_ERROR);

  if ((status & ERROR_FLAG) == 0)
    return false;
  fault->Status = status;
  fault->Stream = ERROR_STREAM(status);
  fault->Address =
      (uint64_t)io->Read32(io->Context, dart, DART_ERROR_HIGH) << 32 |
      io->Read32(io->Context, dart, DART_ERROR_LOW);
  io->Write32(io->Context, dart, DART_ERROR, status);
  return true;
}
