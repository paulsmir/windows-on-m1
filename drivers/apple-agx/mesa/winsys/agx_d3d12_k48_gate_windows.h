/* K48 output gate windows (pure C; agx_d3d12_k48_gate.h, tests/test_agx_k48_gate.py compiles it on the host).
 * From the params words cb[0..12] (our b1 = Metal buffer(1)) and a UAV view of `view` bytes: the byte windows
 * [lo, hi) where k48 writes, clipped to the view, sorted and merged. Apple's m208 listing has three store sites:
 *   atomic or / add on words cb[12] and cb[12]+55 (Metal buffer(6))  -> words [cb[12], cb[12]+56)
 *   one word per item n < cb[0] at cb[6]+n (Metal buffer(5))          -> words [cb[6], cb[6]+cb[0])
 *   nine vec4 per item at vec4 cb[4]+9n (Metal buffer(3), records)   -> vec4 [cb[4], cb[4]+9 cb[0]), records only
 * The first two are applied to every UAV, the records window to the records UAV. Returns the window count (<= 3). */
#ifndef AGX_D3D12_K48_GATE_WINDOWS_H
#define AGX_D3D12_K48_GATE_WINDOWS_H

#define AGX_K48_GATE_PARAM_WORDS 13u

static unsigned agx_k48_gate_windows(const unsigned cb[AGX_K48_GATE_PARAM_WORDS], int records,
                                     unsigned long long view, unsigned long long lo[3], unsigned long long hi[3]) {
  const unsigned long long cap = cb[0];
  const unsigned long long w[3][2] = {{4ull * cb[12], 4ull * cb[12] + 4ull * 56u},
                                      {4ull * cb[6], 4ull * cb[6] + 4ull * cap},
                                      {16ull * cb[4], 16ull * cb[4] + 16ull * 9u * cap}};
  unsigned n = 0, m = 0, i, j, k;
  for (k = 0; k < (records ? 3u : 2u); ++k) {
    const unsigned long long a = w[k][0], b = w[k][1] < view ? w[k][1] : view;
    if (a >= b) continue;
    lo[n] = a;
    hi[n] = b;
    ++n;
  }
  for (i = 1; i < n; ++i) /* insertion sort by lo */
    for (j = i; j > 0 && lo[j] < lo[j - 1]; --j) {
      const unsigned long long tl = lo[j], th = hi[j];
      lo[j] = lo[j - 1];
      hi[j] = hi[j - 1];
      lo[j - 1] = tl;
      hi[j - 1] = th;
    }
  for (i = 0; i < n; ++i) {
    if (m && lo[i] <= hi[m - 1]) {
      if (hi[i] > hi[m - 1]) hi[m - 1] = hi[i];
    } else {
      lo[m] = lo[i];
      hi[m] = hi[i];
      ++m;
    }
  }
  return m;
}

#endif
