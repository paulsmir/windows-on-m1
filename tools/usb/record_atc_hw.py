#!/usr/bin/env python3
"""Records the register writes of m1n1's crossbar, DWC3 and I2C code.

  record_atc_hw.py <m1n1/src>

The unchanged sources run against the register model of tests/atc_hw_model.h.
tests/test_apple_typec_port.py runs the port driver's code through the same
scenarios and compares.  The recording shows equality with m1n1's code; it is not
a recording from hardware.
"""
import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = ROOT / 'tests' / 'fixtures' / 'apple-typec' / 'hw-trace.txt'
SOURCES = ('tbx_dpxbar_plan.c', 'tbx_dpxbar_plan.h', 'hv_usb_dwc3_seq.c', 'hv_usb_dwc3_seq.h',
           'hv_mmio_seq.c', 'hv_mmio_seq.h', 'i2c.c', 'i2c.h')

TYPES = '''#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
'''
UTILS = '''#pragma once
#include "types.h"
#define BIT(n) (1u << (n))
#define ARRAY_SIZE(s) (sizeof(s) / sizeof((s)[0]))
#define min(a, b) ((a) < (b) ? (a) : (b))
u32 read32(u64 a); void write32(u64 a, u32 v); void udelay(u32 us);
static inline void set32(u64 a, u32 v) { write32(a, read32(a) | v); }
static inline int poll32(u64 a, u32 mask, u32 want, u32 limit) {
  do { if ((read32(a) & mask) == want) return 0; udelay(1); } while (--limit);
  return -1;
}
'''
ADT = '''#pragma once
#include "types.h"
extern void *adt;
int adt_path_offset_trace(void *a, const char *p, int *t);
int adt_get_reg(void *a, int *t, const char *p, int i, u64 *b, u64 *s);
int pmgr_adt_power_enable(const char *p);
'''
SIDE = '''#include "utils.h"
#include "adt.h"
#include "i2c.h"
#include "tbx_dpxbar_plan.h"
#include "hv_usb_dwc3_seq.h"
#include "atc_hw_model.h"
void *adt;
int adt_path_offset_trace(void *a, const char *p, int *t) { (void)a; (void)p; (void)t; return 1; }
int adt_get_reg(void *a, int *t, const char *p, int i, u64 *b, u64 *s) {
  (void)a; (void)t; (void)p; (void)i; (void)s; *b = (u64)M_I2C << 32; return 0; }
int pmgr_adt_power_enable(const char *p) { (void)p; return 0; }
u32 read32(u64 a) { return ModelRead((u32)(a >> 32), (u32)a); }
void write32(u64 a, u32 v) { ModelWrite((u32)(a >> 32), (u32)a, v); }
void udelay(u32 us) { M.Clock += us; }
static u32 rd(void *c, u64 a) { (void)c; return read32(a); }
static void wr(void *c, u64 a, u32 v) { (void)c; write32(a, v); }
void SideConnect(uint32_t output, uint32_t input) {
  struct tbx_dpxbar_step s[TBX_DPXBAR_MAX_STEPS];
  int n = tbx_dpxbar_plan_connect(tbx_dpxbar_gen_find("atc-dpxbar,t8103"), output, input, s,
                                  TBX_DPXBAR_MAX_STEPS);
  if (n <= 0) abort();
  for (int i = 0; i < n; i++) {
    u64 a = ((u64)M_XBAR << 32) + s[i].reg;
    write32(a, (read32(a) & ~s[i].clear) | s[i].set);
    if (s[i].delay_us) fprintf(M.Out, "pause %u\\n", s[i].delay_us);
  }
}
static void play(struct hv_mmio_seq *s) {
  struct hv_mmio_backend be = {rd, wr, NULL};
  if (!hv_mmio_seq_start(s)) abort();
  for (u64 t = 0; hv_mmio_seq_step(s, &be, t, 100) == HV_MMIO_SEQ_RUNNING; t++)
    ;
  if (s->state != HV_MMIO_SEQ_DONE) abort();
}
static struct hv_mmio_op ops[64];
void SideUsbStart(void) {
  struct hv_mmio_seq s;
  hv_mmio_seq_init(&s, ops, 64);
  if (!hv_usb_dwc3_record_core_init_host(&s, (u64)M_USB << 32, rd, NULL)) abort();
  play(&s);
}
void SideUsbStop(void) {
  struct hv_mmio_seq s;
  hv_mmio_seq_init(&s, ops, 64);
  hv_usb_dwc3_record_core_exit(&s, (u64)M_USB << 32);
  play(&s);
}
static i2c_dev_t *bus(void) { static i2c_dev_t *b; return b ? b : (b = i2c_init("x")); }
int SideI2cRead(uint8_t address, uint8_t reg, uint8_t *data, size_t size) {
  return i2c_smbus_read(bus(), address, reg, data, size); }
int SideI2cWrite(uint8_t address, uint8_t reg, const uint8_t *data, size_t size) {
  return i2c_smbus_write(bus(), address, reg, data, size); }
int main(int c, char **v) {
  FILE *f = c == 2 ? fopen(v[1], "w") : NULL;
  if (!f) return 1;
  ModelTrace(f);
  return fclose(f);
}
'''


def main():
    src = Path(sys.argv[1])
    head = ['# m1n1 src at ' + subprocess.run(['git', '-C', str(src), 'rev-parse', 'HEAD'],
                                              check=True, capture_output=True,
                                              text=True).stdout.strip()]
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        for name in SOURCES:
            data = (src / name).read_bytes()
            (d / name).write_bytes(data)
            head.append(f'# {name} {hashlib.sha256(data).hexdigest()}')
        for name, text in (('types.h', TYPES), ('utils.h', UTILS), ('adt.h', ADT),
                           ('malloc.h', '#include <stdlib.h>\n'), ('pmgr.h', '#include "adt.h"\n'),
                           ('string.h', '#include_next <string.h>\n'), ('side.c', SIDE)):
            (d / name).write_text(text)
        (d / 'atc_hw_model.h').write_bytes((ROOT / 'tests' / 'atc_hw_model.h').read_bytes())
        subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', '-w', '-I', str(d), '-o', str(d / 'trace'),
                        str(d / 'side.c'),
                        *(str(d / n) for n in SOURCES if n.endswith('.c'))], check=True)
        subprocess.run([str(d / 'trace'), str(d / 'out')], check=True)
        FIXTURE.write_text('\n'.join(head) + '\n' + (d / 'out').read_text())


if __name__ == '__main__':
    main()
