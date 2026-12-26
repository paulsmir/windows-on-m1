/* SPDX-License-Identifier: MIT */
/* Register model shared by the recording of m1n1's code (tools/usb/
 * record_atc_hw.py) and by the test of the port driver's code. */
#ifndef ATC_HW_MODEL_H
#define ATC_HW_MODEL_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { M_I2C, M_USB, M_XBAR, M_PINS, M_PIPE, M_BLOCKS }; /* as ATC_BLOCK */
static const char M_Name[] = "iuxgp";

static struct {
  uint32_t Reg[M_BLOCKS][0x4000];
  uint64_t Clock;
  FILE *Out; /* writes and the pauses between them */

  /* The I2C device: one address, 256 registers. */
  uint8_t Address, Data[256][65], Size[256];
  uint8_t Rx[80];
  uint32_t RxGet, RxPut;
  uint32_t State, Register, Left, Fill;
  uint32_t Busy;    /* reads of the status until idle */
  uint32_t Silent;  /* the device does not answer from this transfer on */
  uint32_t Transfers;
  bool StuckBusy;

  uint32_t ResetReads; /* until the core reset bit clears */
  bool StuckReset;
  bool StuckRun; /* xHCI does not halt */
} M;

static void ModelI2cWrite(uint32_t v) {
  bool start = v & 1u << 8, stop = v & 1u << 9, read = v & 1u << 10;

  if (start && !(v & 1u)) {
    M.State = (v >> 1 & 0x7fu) == M.Address ? 1 : 0;
    M.Transfers++;
    if (M.Silent != 0 && M.Transfers >= M.Silent)
      M.State = 0;
    return;
  }
  if (start) {
    M.State = M.State == 2 ? 5 : 0;
    return;
  }
  if (read) {
    uint32_t n = v & 0xffu;

    if (M.State == 5) {
      M.Rx[M.RxPut++] = M.Size[M.Register];
      for (uint32_t i = 0; i + 1 < n; i++)
        M.Rx[M.RxPut++] = M.Data[M.Register][i];
    }
    M.Busy = 3;
    M.State = 0;
    return;
  }
  switch (M.State) {
  case 1:
    M.Register = v & 0xffu;
    M.State = 2;
    break;
  case 2:
    M.Left = v & 0xffu;
    M.Fill = 0;
    M.State = 3;
    break;
  case 3:
    M.Data[M.Register][M.Fill++] = (uint8_t)v;
    if (stop) {
      if (M.Fill != M.Left)
        abort();
      M.Size[M.Register] = (uint8_t)M.Fill;
      M.State = 0;
    }
    break;
  default:
    break;
  }
  if (stop)
    M.Busy = 3;
}

static uint32_t ModelRead(uint32_t block, uint32_t offset) {
  uint32_t v = M.Reg[block][offset / 4];

  if (block == M_I2C && offset == 0x04)
    return M.RxGet == M.RxPut ? 1u << 8 : M.Rx[M.RxGet++];
  if (block == M_I2C && offset == 0x14) {
    if (M.Busy != 0)
      M.Busy--;
    return M.StuckBusy || M.Busy != 0 ? 1u << 28 : 0;
  }
  if (block == M_USB && offset == 0xc704 && (v & 1u << 30) && !M.StuckReset &&
      ++M.ResetReads == 5)
    v = M.Reg[block][offset / 4] = v & ~(1u << 30);
  return v;
}

static void ModelWrite(uint32_t block, uint32_t offset, uint32_t v) {
  if (M.Out)
    fprintf(M.Out, "%c %03x %08x\n", M_Name[block], (unsigned)offset,
            (unsigned)v);
  if (block == M_I2C && offset == 0x00) {
    ModelI2cWrite(v);
    return;
  }
  if (block == M_I2C && offset == 0x1c)
    M.RxGet = M.RxPut = 0;
  if (block == M_USB && offset == 0xc704 && (v & 1u << 30))
    M.ResetReads = 0;
  M.Reg[block][offset / 4] = v;
  /* xHCI: halted follows run. */
  if (block == M_USB && offset == (M.Reg[M_USB][0] & 0xffu)) {
    if (!(v & 1u) && !M.StuckRun)
      M.Reg[M_USB][offset / 4 + 1] |= 1u;
    if (v & 1u)
      M.Reg[M_USB][offset / 4 + 1] &= ~1u;
  }
}

static void ModelReset(uint32_t pattern) {
  FILE *out = M.Out;

  memset(&M, 0, sizeof(M));
  M.Out = out;
  M.Address = 0x3f;
  for (uint32_t b = 0; b < M_BLOCKS; b++)
    for (uint32_t i = 0; i < 0x4000; i++)
      M.Reg[b][i] = pattern;
}

/* ---- the scenarios both sides run ----------------------------------------- */

void SideConnect(uint32_t output, uint32_t input);
void SideUsbStart(void);
void SideUsbStop(void);
int SideI2cRead(uint8_t address, uint8_t reg, uint8_t *data, size_t size);
int SideI2cWrite(uint8_t address, uint8_t reg, const uint8_t *data,
                 size_t size);

static inline void ModelTrace(FILE *out) {
  static const uint32_t pattern[] = {0, 0xffffffffu, 0x5a5a5a5au};
  static const uint32_t id[] = {0x5533180au, 0x5533190au, 0x5533310bu};
  static const uint8_t bytes[9] = {0x02, 0x07, 0, 1, 2, 3, 4, 5, 0xff};
  uint8_t back[64];

  M.Out = out;
  for (uint32_t p = 0; p < 3; p++) {
    for (uint32_t o = 0; o < 3; o++)
      for (uint32_t i = 0; i < 2; i++) {
        ModelReset(pattern[p]);
        fprintf(out, "connect %u %u %u\n", (unsigned)p, (unsigned)o,
                (unsigned)i);
        SideConnect(o, i);
      }
    for (uint32_t i = 0; i < 3; i++)
      for (uint32_t power = 0; power < 4; power++) {
        ModelReset(pattern[p] & ~(1u << 30));
        M.Reg[M_USB][0xc120 / 4] = id[i];
        M.Reg[M_USB][0xc144 / 4] = power << 24;
        fprintf(out, "usb %u %u %u\n", (unsigned)p, (unsigned)i,
                (unsigned)power);
        SideUsbStart();
        fprintf(out, "stop\n");
        SideUsbStop();
      }
  }
  for (size_t n = 1; n <= 64; n = n == 1 ? 4 : n == 4 ? 9 : n == 9 ? 64 : 65) {
    ModelReset(0);
    fprintf(out, "i2c %u\n", (unsigned)n);
    memset(back, 0, sizeof(back));
    for (size_t i = 0; i < n; i++)
      back[i] = bytes[i % 9];
    if (SideI2cWrite(0x3f, 0x16, back, n) != (int)n)
      abort();
    memset(back, 0, sizeof(back));
    if (SideI2cRead(0x3f, 0x16, back, n) != (int)n)
      abort();
    for (size_t i = 0; i < n; i++)
      fprintf(out, "%02x%s", back[i], i + 1 == n ? "\n" : "");
  }
  M.Out = NULL;
}

#endif
