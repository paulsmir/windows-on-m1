/* Path-B C2/C3 levers (apple_agx_sgx_power_levers.h): write order, values, RMW semantics, the poke decision. */
#include "apple_agx_sgx_power_levers.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned int regs[0x1010000 / 4];
static unsigned int log_off[64], log_val[64], nlog, nread;
static unsigned int rd(void *c, unsigned int off) { (void)c; ++nread; return regs[off / 4]; }
static void wr(void *c, unsigned int off, unsigned int v) {
  (void)c; assert(nlog < 64); log_off[nlog] = off; log_val[nlog] = v; ++nlog; regs[off / 4] = v; }

int main(void) {
  unsigned int i, j;
  /* mode 1: the 50 macOS writes, exactly in table order, no reads */
  nlog = nread = 0;
  assert(AppleAgxSgxApplyPowerOnTunables(APPLE_AGX_SGX_TUNABLES_MACOS, rd, wr, 0) == 50u && nlog == 50u && !nread);
  for (i = 0; i < 50u; ++i)
    assert(log_off[i] == AppleAgxSgxMacosPowerOn[i].Offset && log_val[i] == AppleAgxSgxMacosPowerOn[i].Value);
  assert(log_off[0] == 0x1000000u && log_val[0] == 0x10u && log_off[49] == 0x10082c0u && log_val[49] == 0x7u);
  for (i = 0; i < 50u; ++i)  /* all inside win0+0x1000000..0x100ffff, 4-byte aligned, below the wake-poke register */
    assert(AppleAgxSgxMacosPowerOn[i].Offset >= 0x1000000u && AppleAgxSgxMacosPowerOn[i].Offset < 0x1010000u &&
           !(AppleAgxSgxMacosPowerOn[i].Offset & 3u));
  /* the Asahi entries are a subset of macOS's: same offsets, macOS's value has the set bits inside the clear mask */
  for (i = 0; i < APPLE_AGX_SGX_ASAHI_POWER_ON_ENTRIES; ++i) {
    const APPLE_AGX_SGX_MASK *e = &AppleAgxSgxAsahiPowerOn[i];
    bool found = false;
    for (j = 0; j < 50u; ++j)
      if (AppleAgxSgxMacosPowerOn[j].Offset == e->Offset) {
        found = true;
        assert((AppleAgxSgxMacosPowerOn[j].Value & e->Clear) == e->Set);
      }
    assert(found);
  }
  /* mode 2: read-modify-write, bits outside the clear mask kept */
  memset(regs, 0xa5, sizeof(regs));
  nlog = nread = 0;
  assert(AppleAgxSgxApplyPowerOnTunables(APPLE_AGX_SGX_TUNABLES_ASAHI, rd, wr, 0) == 7u && nlog == 7u && nread == 7u);
  assert(regs[0x1000030 / 4] == 0x50014u);                                   /* full clear */
  assert(regs[0x1000800 / 4] == ((0xa5a5a5a5u & ~0x100u) | 0x100u));        /* one bit */
  assert(regs[0x1000400 / 4] == ((0xa5a5a5a5u & ~0x400103ffu) | 0x40010001u));
  /* off, unknown mode, missing callbacks: nothing touched */
  nlog = nread = 0;
  assert(AppleAgxSgxApplyPowerOnTunables(APPLE_AGX_SGX_TUNABLES_OFF, rd, wr, 0) == 0u);
  assert(AppleAgxSgxApplyPowerOnTunables(3u, rd, wr, 0) == 0u);
  assert(AppleAgxSgxApplyPowerOnTunables(APPLE_AGX_SGX_TUNABLES_MACOS, rd, 0, 0) == 0u);
  assert(AppleAgxSgxApplyPowerOnTunables(APPLE_AGX_SGX_TUNABLES_ASAHI, 0, wr, 0) == 0u);
  assert(nlog == 0u && nread == 0u);
  /* C3 decision */
  assert(!AppleAgxSgxWakePokeDue(0u, 100u, 50u));                 /* off */
  assert(!AppleAgxSgxWakePokeDue(1001u, 100000u, 0u));            /* out of range = off */
  assert(AppleAgxSgxWakePokeDue(20u, 5u, 0u));                    /* first doorbell */
  assert(!AppleAgxSgxWakePokeDue(20u, 119u, 100u));               /* busy: 19 ms */
  assert(AppleAgxSgxWakePokeDue(20u, 120u, 100u));                /* quiet for the threshold */
  assert(AppleAgxSgxWakePokeDue(20u, 90u, 100u));                 /* clock went back: poke rather than skip */
  assert(APPLE_AGX_SGX_WAKE_POKE_OFFSET == 0xd14000u && APPLE_AGX_SGX_WAKE_POKE_VALUE == 0x70001u);
  puts("SGX_LEVERS_OK");
  return 0;
}
