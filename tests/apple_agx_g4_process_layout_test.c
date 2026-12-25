#include "apple_agx_g4_submit.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* The rule before scenes were sized for the GPU (eight clusters for all). */
static void reserved_bytes(const APPLE_AGX_G4_NATIVE_RENDER *r, unsigned out[9]) {
  const unsigned long long x = ((((r->WidthPx + 31u) / 32u + 3u) / 4u + 3u) / 4u) * 4u,
      y = ((((r->HeightPx + 31u) / 32u + 3u) / 4u + 3u) / 4u) * 4u;
  const unsigned long long u = (32u / r->UtileWidthPx) * (32u / r->UtileHeightPx);
  const unsigned long long raw[9] = {512, 256, 0x400000, 0x10080, 4ULL * ((5ULL * x * y * u + 3ULL) / 4ULL) * 16ULL,
      0x200, 8ULL * u * x * y * 16ULL * 8ULL, 9ULL * 0x7e0ULL, 0x8000};
  for (unsigned i = 0; i < 9; ++i) out[i] = (unsigned)((raw[i] + 0xffffULL) & ~0xffffULL);
}
/* Which bug: a TPC range below what the firmware is told is overwritten memory;
 * a changed 32x32 size moves the storage of every single-sampled renderer. */
static void sizes_follow_the_gpu(void) {
  static const unsigned short dims[] = {1, 32, 33, 512, 720, 1080, 1600, 2560, 4096, 16384};
  static const unsigned char utiles[3][2] = {{32, 32}, {32, 16}, {16, 16}};
  static const unsigned clusters[] = {0, 1, 2, 4, 8, 16};
  for (unsigned n = 0; n < 10u * 10u * 3u * 6u; ++n) {
    APPLE_AGX_G4_NATIVE_RENDER r = {0};
    APPLE_AGX_G4_PROCESS_RANGE ranges[9] = {{0}};
    const unsigned c = clusters[n / 300u], small = n / 100u % 3u;
    unsigned old[9], now[9], least[9];
    r.Layers = r.Samples = 1;
    r.WidthPx = dims[n % 10u]; r.HeightPx = dims[n / 10u % 10u];
    r.UtileWidthPx = utiles[small][0]; r.UtileHeightPx = utiles[small][1];
    reserved_bytes(&r, old);
    assert(AppleAgxG4SceneRequiredBytes(&r, c, now) && AppleAgxG4ProcessRequiredBytes(&r, least));
    for (unsigned i = 0; i < 9; ++i) {
      ranges[i].Bytes = now[i];
      assert(now[i] >= least[i]);
      if (c <= 8u && (!small || !c || (i != 3u && i != 6u))) assert(now[i] == old[i]);
      if (c <= 8u) assert(now[i] <= old[i]);
    }
    assert(now[6] >= AppleAgxG4TpcBytes(&r) * (c ? c : 1u));
    assert(now[3] >= (c == 1u && small ? 0x80u : 0x10080u));
    if (c && small) assert(now[6] - AppleAgxG4TpcBytes(&r) * c < 0x10000u);
    assert(AppleAgxG4SceneHoldsRender(&r, c, ranges));
    for (unsigned i = 0; i < 9; ++i) {
      ranges[i].Bytes = least[i] - 0x10000u;
      assert(!AppleAgxG4SceneHoldsRender(&r, c, ranges));
      ranges[i].Bytes = now[i];
    }
    ranges[6].Bytes = (unsigned)(AppleAgxG4TpcBytes(&r) * (c ? c : 1u) - 1u);
    assert(!AppleAgxG4TpcHolds(&r, c, &ranges[6]) && !AppleAgxG4SceneHoldsRender(&r, c, ranges));
    ++ranges[6].Bytes;
    assert(AppleAgxG4TpcHolds(&r, c, &ranges[6]));
  }
}

int main(void) {
  APPLE_AGX_G4_NATIVE_RENDER render;
  unsigned int bytes[APPLE_AGX_G4_PROCESS_RANGE_COUNT];
  APPLE_AGX_G4_PROCESS_RANGE ranges[APPLE_AGX_G4_PROCESS_RANGE_COUNT] = {0};
  APPLE_AGX_G4_PRIVATE_HEADER_V2 header = {0};
  sizes_follow_the_gpu();
  memset(&render, 0, sizeof(render));
  render.WidthPx = render.HeightPx = 32;
  render.Layers = 1;
  render.UtileWidthPx = render.UtileHeightPx = 16;
  assert(AppleAgxG4ProcessRequiredBytes(&render, bytes));
  assert(bytes[0] == 0x10000 && bytes[1] == 0x10000);
  assert(bytes[2] == 0x400000 && bytes[3] == 0x10000);
  assert(bytes[4] == 0x10000 && bytes[5] == 0x10000);
  assert(bytes[6] == 0x10000 && bytes[7] == 0x10000 &&
         bytes[8] == 0x10000);
  render.WidthPx = 2560;
  render.HeightPx = 1600;
  assert(AppleAgxG4ProcessRequiredBytes(&render, bytes));
  assert(bytes[2] == 0x400000);
  assert(bytes[2] / 0x20000u == 32u); /* 80x50 tiles, 32 blocks. */
  assert(bytes[4] == 0x20000);
  assert(bytes[6] == 0x30000); /* one cluster: 0x28000 */
  for (unsigned i = 0; i < APPLE_AGX_G4_PROCESS_RANGE_COUNT; ++i) {
    ranges[i].Va = 0x1000000ULL + (unsigned long long)i * 0x1000000ULL;
    ranges[i].Bytes = bytes[i];
  }
  assert(AppleAgxG4ComposeHeaderV2(&header, &render, 0x20000ULL,
                                    248u, APPLE_AGX_G4_COLOR_BGRA8, ranges));
  assert(header.Base.Version == APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA &&
         header.Base.HeaderBytes == sizeof(header) &&
         header.Base.CommandVa == 0x20000ULL &&
         header.Process[2].Bytes == 0x400000u);
  ranges[4].Va = ranges[2].Va;
  assert(!AppleAgxG4ComposeHeaderV2(&header, &render, 0x20000ULL,
                                     248u, APPLE_AGX_G4_COLOR_BGRA8, ranges));
  ranges[4].Va = 0x1000000ULL + 4ULL * 0x1000000ULL;
  /* M2-f9a (EXP1269): a render above the 32-block TVB window asks for the
   * window, not its tile-count minimum (2048x8192 asked 16 MiB and was
   * refused). Asahi buffer.rs: when the heap runs out of pages the firmware
   * performs a partial render transparently. The scene's tile array and TPC
   * still scale with the render. */
  render.UtileWidthPx = render.UtileHeightPx = 32;
  render.WidthPx = 2048;
  render.HeightPx = 8192;
  assert(AppleAgxG4ProcessRequiredBytes(&render, bytes));
  assert(bytes[2] == APPLE_AGX_G4_TVB_WINDOW_BLOCKS * 0x20000u);
  assert(bytes[6] == 0x100000u); /* 64 x 256 tiles: TPC grows with the scene */
  render.WidthPx = render.HeightPx = 8192;
  assert(AppleAgxG4ProcessRequiredBytes(&render, bytes));
  assert(bytes[2] == 0x400000u && bytes[6] == 0x400000u);
  assert(AppleAgxG4MinTvbBlocks(2048, 4096) == 32u &&
         AppleAgxG4MinTvbBlocks(2048, 8192) == 32u &&
         AppleAgxG4MinTvbBlocks(16384, 16384) == 32u &&
         AppleAgxG4MinTvbBlocks(1280, 800) == 8u);
  render.WidthPx = 2560;
  render.HeightPx = 1600;
  render.UtileWidthPx = render.UtileHeightPx = 16;
  render.WidthPx = 0;
  assert(!AppleAgxG4ProcessRequiredBytes(&render, bytes));
  render.WidthPx = 2560;
  render.UtileWidthPx = 8;
  assert(!AppleAgxG4ProcessRequiredBytes(&render, bytes));
  puts("apple_agx_g4_process_layout_test: PASS");
  return 0;
}
