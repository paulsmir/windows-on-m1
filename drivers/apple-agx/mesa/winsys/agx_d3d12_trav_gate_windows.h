/* Traversal (7aa43c6c) transplant gate windows (pure C; agx_d3d12_k48_gate.h, tests/test_agx_trav_gate.py compiles it
 * on the host). Profile 1 of the K48 output gate (APPLE_AGX_D3D12_GATE_PROFILE=trav).
 * Params: the first six words cb[0..5] of our b1 (CBV slot 1 = Metal buffer(1) = Apple's u2_u3; Apple's preamble loads
 * u18..u25 from them, ABI_EQUALITY). UAV slot s = Metal buffer s + 2 (our push order: CBV b0 = buffer 0, b1 = buffer 1,
 * SSBO k = UAV u k = buffer k + 2; the verdict cross-checks the roles from the counters, tools/agx_trav_gate.py).
 * Store sites (m183 listing, the traversal REPORT store-site table):
 *   slot 2 (buffer 4, u8)   4 x vec4 store at vec4 cb3 + 4i + k, k < 4, slot i < cb1 -> bytes [16 cb3, 16 cb3 + 64 cb1)
 *   slot 3 (buffer 5, u10)  one word at cb4 + i, i < cb1                             -> bytes [4 cb4, 4 cb4 + 4 cb1)
 *   slot 4 (buffer 6, u12)  one 16-byte record at word 4j, slot j < cb0              -> bytes [0, 16 cb0)
 *   slot 5 (buffer 7, u14)  leaf counter atomic, word cb5 + 8                        -> bytes [4 cb5 + 32, 4 cb5 + 36)
 *   slot 6 (buffer 8, u16)  flags atomic or at word cb5, record counter at cb5 + 31 -> bytes [4 cb5, 4 cb5 + 128)
 * agx_trav_gate_window() returns the core window of one slot ([core_lo, core_hi), view-relative bytes) and the captured
 * window (core +- AGX_TRAV_GATE_MARGIN, clipped to the view): 1 = window, 0 = the slot is not written (or empty),
 * -1 = the core window does not lie inside the view. Apple's kernel has no bounds checks; ours guards the three atomics
 * with exactly these words (ABI_EQUALITY rows "guard word") and its root-view stores are unguarded like Apple's, so -1
 * is the only case where the two kernels can behave differently: the gate refuses (reason 7) instead of comparing. */
#ifndef AGX_D3D12_TRAV_GATE_WINDOWS_H
#define AGX_D3D12_TRAV_GATE_WINDOWS_H

#define AGX_TRAV_GATE_PARAM_WORDS 6u
#define AGX_TRAV_GATE_MARGIN 4096ull /* bytes captured on each side of a core window: writes next to it must not differ */
#define AGX_TRAV_SLOT_RECORDS 2u
#define AGX_TRAV_SLOT_IDS 3u
#define AGX_TRAV_SLOT_LEAVES 4u
#define AGX_TRAV_SLOT_LEAFCTR 5u
#define AGX_TRAV_SLOT_FLAGS 6u

static int agx_trav_gate_window(const unsigned cb[AGX_TRAV_GATE_PARAM_WORDS], unsigned slot, unsigned long long view,
                                unsigned long long *core_lo, unsigned long long *core_hi, unsigned long long *lo,
                                unsigned long long *hi) {
  unsigned long long a = 0ull, b = 0ull;
  switch (slot) {
  case AGX_TRAV_SLOT_RECORDS: a = 16ull * cb[3]; b = a + 64ull * cb[1]; break;
  case AGX_TRAV_SLOT_IDS: a = 4ull * cb[4]; b = a + 4ull * cb[1]; break;
  case AGX_TRAV_SLOT_LEAVES: a = 0ull; b = 16ull * cb[0]; break;
  case AGX_TRAV_SLOT_LEAFCTR: a = 4ull * cb[5] + 32ull; b = a + 4ull; break;
  case AGX_TRAV_SLOT_FLAGS: a = 4ull * cb[5]; b = a + 128ull; break;
  default: return 0;
  }
  if (a >= b) return 0;
  /* our guard compares (cb5 << 2) + 127 / + 35 in 32 bits: past 2^32 it is meaningless (REPORT: wrap case) */
  if (b > view || b > 0xffffffffull) return -1;
  *core_lo = a;
  *core_hi = b;
  *lo = a > AGX_TRAV_GATE_MARGIN ? a - AGX_TRAV_GATE_MARGIN : 0ull;
  *hi = b + AGX_TRAV_GATE_MARGIN < view ? b + AGX_TRAV_GATE_MARGIN : view;
  return 1;
}

#endif
