"""EXP3292: a windowed Direct3D 9 game with an R5G6B5 back buffer lost its
device at the first present.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?  D3D9On12 presents a render
target it created itself.  A back-buffer format that CreateHeapAndResource
does not give a presentation allocation is refused at Present; one it does
give must be stored as BGRA8 or RGBA8, the only formats of the presentation
contract, and rendered in its own texture when they differ.  Both decisions
are compiled here from the shipped source.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
CONTRACT = ROOT / 'drivers/apple-agx/render-admission/include/render_allocation.h'

SHIM = r'''
#include <cstdio>
enum DXGI_FORMAT { DXGI_FORMAT_R16G16B16A16_FLOAT = 10, DXGI_FORMAT_R10G10B10A2_UNORM = 24, DXGI_FORMAT_R11G11B10_FLOAT = 26,
  DXGI_FORMAT_R8G8B8A8_UNORM = 28, DXGI_FORMAT_B5G6R5_UNORM = 85, DXGI_FORMAT_B5G5R5A1_UNORM = 86, DXGI_FORMAT_B8G8R8A8_UNORM = 87, DXGI_FORMAT_B8G8R8X8_UNORM = 88,
  DXGI_FORMAT_B8G8R8A8_UNORM_SRGB = 91, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB = 93 };
enum { AGX_D3D12_BIND_RENDER_TARGET = 1, AGX_D3D12_BIND_SAMPLER = 2, D3D12DDI_HEAP_FLAG_PRIMARY = 16 };
typedef int HRESULT;
#define FAILED(x) ((x) < 0)
static bool FloatBackBuffers() { return true; }
#define AGX_D3D12_PRESENTATION_MAX_EXTENT @@EXTENT@@
struct Arg { DXGI_FORMAT Format; int MipLevels, DepthOrArraySize; unsigned long long Width; unsigned Height; };
struct Heap { int Flags; };
struct Runtime { void *handle; };
struct AGX_D3D12_BUFFER { void *Resource; };
static DXGI_FORMAT rendered;
static HRESULT AgxD3d12OwnerCreateTexture2D(int, DXGI_FORMAT f, int, int, unsigned, unsigned, unsigned, int, AGX_D3D12_BUFFER *b, unsigned) {
  rendered = f; b->Resource = b; return 0; }
static bool selects(DXGI_FORMAT format, unsigned bind, int flags, unsigned long long width = 64, unsigned height = 64) {
  const bool placed = false; const Arg arg = {format, 1, 1, width, height}, *resource_arg = &arg; const Heap h = {flags}, *heap_arg = &h;
  const Runtime runtime_resource = {&rendered};
  @@SELECT@@
  return presentable;
}
static int storage(DXGI_FORMAT format, unsigned samples) {
  const int owner = 0, width = 1, height = 1, shader_resource = 0, bytes = 0;
  rendered = static_cast<DXGI_FORMAT>(0);
  @@STORAGE@@
  return format;
}
int main() {
  const struct { DXGI_FORMAT app; int store; bool own; } back[] = {
    {DXGI_FORMAT_B8G8R8A8_UNORM, 87, false}, {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 91, false}, {DXGI_FORMAT_R8G8B8A8_UNORM, 28, false},
    {DXGI_FORMAT_B8G8R8X8_UNORM, 87, true}, {DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, 91, true}, {DXGI_FORMAT_R10G10B10A2_UNORM, 28, true},
    {DXGI_FORMAT_B5G6R5_UNORM, 87, true}, {DXGI_FORMAT_B5G5R5A1_UNORM, 87, true},
    {DXGI_FORMAT_R16G16B16A16_FLOAT, 28, true}};
  for (const auto &b : back) {
    const int flags = b.app == DXGI_FORMAT_R16G16B16A16_FLOAT ? 0x30 : 0x20; /* D3D9On12: no PRIMARY mark */
    if (!selects(b.app, 1, flags)) { printf("format %d cannot be presented\n", b.app); return 1; }
    if (selects(b.app, 0, flags)) { printf("format %d without a render target\n", b.app); return 1; }
    /* a larger render target is legal (16384) and must stay an ordinary texture */
    if (!selects(b.app, 1, flags, 8192, 8192) || selects(b.app, 1, flags, 8193, 64) || selects(b.app, 1, flags, 64, 8193) ||
        selects(b.app, 1, flags, (1ull << 32) + 64, 64)) {
      printf("format %d: wrong size limit\n", b.app); return 1; }
    for (unsigned samples = 1; samples <= 4; samples *= 2) {
      const int store = storage(b.app, samples);
      if (store != b.store || (rendered != 0) != (b.own || samples > 1) || (rendered && rendered != b.app)) {
        printf("format %d x%u stored as %d, rendered as %d\n", b.app, samples, store, rendered); return 1; }
    }
  }
  if (selects(DXGI_FORMAT_R11G11B10_FLOAT, 1, 0x20) || selects(DXGI_FORMAT_R16G16B16A16_FLOAT, 1, 0x20)) return 1;
}
'''


class PresentationFormats(unittest.TestCase):
    def test_every_back_buffer_format_is_presentable_in_a_stored_format(self):
        select = re.search(r'const bool presentable = .*?;\n', DDI.read_text(), re.S).group(0)
        # the limit of the contract itself, umd.c refuses a larger one
        extent = re.search(r'#define ADMISSION_PRESENTATION_MAX_EXTENT (\w+)', CONTRACT.read_text()).group(1)
        owner = OWNER.read_text()
        self.assertIn('static_assert(AGX_D3D12_PRESENTATION_MAX_EXTENT == ADMISSION_PRESENTATION_MAX_EXTENT', owner)
        start = owner.index('  const bool wide = format == ')
        storage = owner[start:owner.index('  (void)collect_presentations(owner);', start)]
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / 'formats.cpp', Path(tmp) / 'formats'
            source.write_text(SHIM.replace('@@SELECT@@', select).replace('@@STORAGE@@', storage)
                              .replace('@@EXTENT@@', extent))
            built = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Werror', str(source), '-o', str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], text=True, capture_output=True)
            self.assertEqual(ran.returncode, 0, ran.stdout)

    def test_the_undefined_bit_of_x1r5g5b5_does_not_make_a_window_transparent(self):
        # Old games clear with alpha 0; stored as BGRA8 alpha 0 the window
        # vanishes, the C66b defect of X8R8G8B8.
        owner = OWNER.read_text()
        start = owner.index('extern "C" HRESULT AgxD3d12OwnerPreparePresent(')
        prepare = owner[start:owner.index('\n}\n', start)]
        self.assertRegex(prepare, r'blit\.src\.format = record->Converted->format == PIPE_FORMAT_B5G5R5A1_UNORM \? '
                                  r'PIPE_FORMAT_B5G5R5X1_UNORM\s+: record->Converted->format;')


if __name__ == '__main__':
    unittest.main()
