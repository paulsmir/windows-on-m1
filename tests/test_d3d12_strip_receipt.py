"""EXP3303: half of an overlay's message was missing in a windowed game.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?  The receipt is read to decide
whether the driver or the application cut a draw, so each word must be what its
comment names. It must write nothing and cost no memory copy without a full
trace, stop at 64 lines, and start again after a present: a game that draws
thousands of strips would otherwise fill the trace and change its own timing.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'

FIXTURE = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
using UINT = unsigned; using HRESULT = int; using LONG = int; using BOOL = int;
#define S_OK 0
struct RECT { LONG left, top, right, bottom; };
struct pipe_resource { unsigned nr_samples; };
struct pipe_surface { pipe_resource *texture; };
struct pipe_framebuffer_state { uint16_t width, height; pipe_surface cbufs[8], zsbuf; };
struct AGX_D3D12_GRAPHICS { unsigned DepthReceipt; unsigned long long StatsHash[5]; };
struct AGX_D3D12_DRAW { AGX_D3D12_GRAPHICS *Pipeline; unsigned NumRtvs, Topology, VertexCount; float Viewport[6]; RECT Scissor; struct { const void *Buffer; } Indirect; };
struct AGX_D3D12_OWNER { UINT StripReceipts; };
static bool full; static unsigned lines, asked; static UINT word[13];
static BOOL AdmissionUmdDiagnosticEnabled() { ++asked; return full; }
static void AdmissionUmdDiagnostic(const char *stage, HRESULT, const UINT *v, UINT n) {
  assert(!strcmp(stage, "measure-d3d12-strip") && n == 13); ++lines; memcpy(word, v, sizeof(word)); }
/* RECEIPT */
static UINT bits(float f) { UINT u; memcpy(&u, &f, 4); return u; }
int main() {
  pipe_resource four = {4}, one = {1};
  AGX_D3D12_GRAPHICS pso = {0x41, {1, 2, 3, 4, 0x1122334455667788ull}};
  AGX_D3D12_DRAW draw = {&pso, 1, 5, 4, {1.5f, 2, 2560, 1440, 0, 1}, {3, 80, 2560, 1520}, {nullptr}};
  pipe_framebuffer_state fb = {}; fb.width = 2560; fb.height = 1600; fb.cbufs[0].texture = &four; fb.zsbuf.texture = &one;
  AGX_D3D12_OWNER owner = {};
  strip_receipt(&owner, &draw, &fb); assert(!lines && !owner.StripReceipts && asked == 1);
  full = true;
  strip_receipt(&owner, &draw, &fb);
  const UINT want[13] = {0, 2560u | 1600u << 16, 4, bits(1.5f), bits(2), bits(2560), bits(1440), 3, 80, 2560, 1520, 0x49, 0x55667788u};
  assert(lines == 1 && !memcmp(word, want, sizeof(want)));
  fb.zsbuf.texture = nullptr; strip_receipt(&owner, &draw, &fb); assert(lines == 2 && word[0] == 1 && word[11] == 0x41);
  /* only strips of four; other draws do not even ask for the trace */
  asked = 0;
  draw.VertexCount = 6; strip_receipt(&owner, &draw, &fb); draw.VertexCount = 4;
  draw.Topology = 4; strip_receipt(&owner, &draw, &fb); draw.Topology = 5;
  draw.Indirect.Buffer = &pso; strip_receipt(&owner, &draw, &fb); draw.Indirect.Buffer = nullptr;
  assert(lines == 2 && !asked);
  for (int i = 0; i < 100; ++i) strip_receipt(&owner, &draw, &fb);
  assert(lines == 64 && word[0] == 63);
  owner.StripReceipts = 0; strip_receipt(&owner, &draw, &fb); assert(lines == 65 && !word[0]);
}
'''


class StripReceipt(unittest.TestCase):
    def test_words_limit_and_silence(self):
        code = block(OWNER.read_text(), 'static void strip_receipt(')
        with tempfile.TemporaryDirectory() as directory:
            unit, program = Path(directory) / 'strip.cpp', Path(directory) / 'strip'
            unit.write_text(FIXTURE.replace('/* RECEIPT */', code))
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror',
                            '-fsanitize=address,undefined', unit, '-o', program], check=True)
            subprocess.run([program], check=True)

    def test_each_present_starts_a_new_count(self):
        present = block(OWNER.read_text(), 'extern "C" HRESULT AgxD3d12OwnerPreparePresent(')
        self.assertIn('owner->StripReceipts = 0;', present)


if __name__ == '__main__':
    unittest.main()
