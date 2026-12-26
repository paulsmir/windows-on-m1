"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP3286: a game cleared one 128x128 tile of a 1024x1024 target; the refusal
of a partial rectangle failed its command list and removed the device. The
driver's own owner clears and blitter wrappers run against a pixel model:
exactly the union of the clipped rectangles changes, in the named plane,
level and layers only, integer colours are clamped as in a whole clear, and a
whole level is still one fast pipe->clear. The recorders split a clear with
more than eight rectangles without losing one.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block
from test_dxbc_to_nir import local_tree, host_flags

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
OWNER = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
SCENE = (WINSYS / 'agx_win32_asahi_scene.c').read_text()
DDI = (ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()

RECORD = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#define APIENTRY
#define S_OK 0
#define E_INVALIDARG (-1)
typedef void VOID; typedef unsigned UINT; typedef int HRESULT; typedef float FLOAT; typedef unsigned char UINT8; typedef unsigned long SIZE_T;
struct RECT { int left, top, right, bottom; }; typedef RECT D3D12DDI_RECT;
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; }; struct D3D12DDI_CPU_DESCRIPTOR_HANDLE { SIZE_T ptr; };
enum { kDescriptorRtv = 1, kDescriptorDsv, kDescriptorUavBuffer, kDescriptorUavTypedBuffer, kDescriptorUavTexture,
       kCommandClear, kCommandClearDepth, kCommandClearUav, kListCommands = 8 };
struct AgxD3d12Descriptor { UINT kind; void *heap; };
TYPES
struct AgxD3d12Command { UINT kind; AgxD3d12Clear clear; AgxD3d12ClearDepth clear_depth; AgxD3d12ClearUav clear_uav; };
struct AgxD3d12CommandList { UINT commands; AgxD3d12Command command[kListCommands]; };
static UINT errors;
static void ListError(AgxD3d12CommandList *, HRESULT) { ++errors; }
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *, UINT) {}
static AgxD3d12Command *AppendCommand(AgxD3d12CommandList *l) { assert(l->commands < kListCommands); auto *c = &l->command[l->commands++]; memset(c, 0, sizeof(*c)); return c; }
FUNCTIONS
int main() {
  static AgxD3d12CommandList list; const D3D12DDI_HCOMMANDLIST h = {&list}; RECT r[65];
  for (int i = 0; i < 65; ++i) r[i] = {i, i + 1, i + 2, i + 3};
  AgxD3d12Descriptor d[] = {{kDescriptorRtv, r}, {kDescriptorDsv, r}, {kDescriptorUavTexture, r}};
  const FLOAT color[4] = {1, 2, 3, 4}; const UINT words[4] = {1, 2, 3, 4};
  const auto record = [&](UINT k, UINT n) { list.commands = errors = 0; const D3D12DDI_CPU_DESCRIPTOR_HANDLE v = {reinterpret_cast<SIZE_T>(&d[k])};
    if (k == 0) ClearRenderTargetView(h, v, color, n, r); else if (k == 1) ClearDepthStencilView(h, v, 2, 0.5f, 9, n, r); else RecordClearUav(h, v, words, 0, n, r); };
  for (UINT k = 0; k < 3; ++k) {
    for (UINT n : {0u, 1u, 8u, 9u, 17u, 64u}) {
      record(k, n); assert(!errors && list.commands == (n ? (n + 7) / 8 : 1)); UINT seen = 0;
      for (UINT c = 0; c < list.commands; ++c) {
        const auto &q = list.command[c]; const UINT count = k == 0 ? q.clear.rects : k == 1 ? q.clear_depth.rects : q.clear_uav.rects;
        const RECT *p = k == 0 ? q.clear.rect : k == 1 ? q.clear_depth.rect : q.clear_uav.rect;
        assert(q.kind == kCommandClear + k && (count || !n)); /* zero rects is the whole view: never a split-off piece */
        assert(k == 0 ? q.clear.color[3] == 4 : k == 1 ? q.clear_depth.flags == 2 && q.clear_depth.stencil == 9 : q.clear_uav.values[3] == 4);
        for (UINT i = 0; i < count; ++i, ++seen) assert(!memcmp(&p[i], &r[seen], sizeof(RECT)));
      }
      assert(seen == n);
    }
    record(k, 65); assert(errors == 1 && !list.commands);
  }
}
'''


class ClearRects(unittest.TestCase):
    def run_program(self, source, flags=(), libs=()):
        with tempfile.TemporaryDirectory(prefix='d3d12-clear-rects-') as tmp:
            cpp, exe = Path(tmp) / 'a.cpp', Path(tmp) / 'a'
            cpp.write_text(source)
            built = subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', *flags, str(cpp),
                                    '-o', str(exe), *libs], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-4000:])
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=100)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr[-4000:])

    def test_pixels(self):
        build, mesa = local_tree('accelerated-desktop-ad03', 'mesa-build'), local_tree('reference', 'mesa')
        sdk = local_tree('reference', 'winsdk26100')
        if not build or not mesa or not sdk:
            self.skipTest('host Mesa unavailable')
        scene = '\n'.join(block(SCENE, m) for m in ('static struct agx_query *swap_ps_invocations(', 'int AgxWin32AsahiClearRenderTargetRect(', 'int AgxWin32AsahiClearDepthStencilRect('))
        owner = '\n'.join(block(OWNER, m) for m in (
            'static unsigned level_extent(unsigned extent, unsigned level) {',
            'static unsigned texture_layer_extent(const struct pipe_resource *resource,unsigned level) {',
            'static bool clear_view_layers(', 'static int clear_integer_kind(', 'extern "C" HRESULT AgxD3d12OwnerClearRenderTarget(',
            'extern "C" HRESULT AgxD3d12OwnerClearDepthStencil('))
        clamp = block((mesa / 'src/gallium/auxiliary/util/u_helpers.c').read_text(), 'util_clamp_color(')
        source = (ROOT / 'tests/d3d12_clear_rects_fixture.cpp').read_text()
        source = source.replace('/* CLAMP */', 'union pipe_color_union ' + clamp)
        source = source.replace('/* SCENE */', scene).replace('/* OWNER */', owner)
        libs = [build / p for p in ('src/util/libmesa_util.a', 'src/util/libmesa_util_simd.a', 'src/c11/impl/libmesa_util_c11.a',
                                    'src/util/blake3/libblake3.a')]
        self.run_program(source, [*host_flags(build), '-I', str(mesa / 'src/gallium/include'), '-I', str(mesa / 'src/gallium/auxiliary'),
                                  '-I', str(mesa / 'src'), '-I', str(sdk / 'shared')],
                         [*map(str, libs), '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread'])

    def test_recorders_keep_every_rectangle(self):
        types = '\n'.join(['static constexpr UINT kClearRects = 8;'] + [block(DDI, m) + ';' for m in (
            'struct AgxD3d12Clear {', 'struct AgxD3d12ClearDepth {', 'struct AgxD3d12ClearUav {')])
        functions = '\n'.join(block(DDI, m) for m in ('static UINT ClearPieces(', 'static VOID APIENTRY ClearRenderTargetView(',
                                                      'static VOID APIENTRY ClearDepthStencilView(', 'static void RecordClearUav('))
        self.run_program(RECORD.replace('TYPES', types, 1).replace('FUNCTIONS', functions, 1))


if __name__ == '__main__':
    unittest.main()
