"""EXP3292: Direct3D 11 on 12 showed only the clear colour.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?  A D3D12 pipeline whose
depth state is on (the Direct3D 11 default) drawing without a depth-stencil
view: the depth and stencil tests must pass, so the pipeline's state must not
reach the GPU, and it must come back with the next bound view.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'

SHIM = r'''
#include <cstdio>
struct pipe_depth_stencil_alpha_state { unsigned depth_enabled, depth_writemask, stencil[2]; };
struct pipe_context { void *(*create_depth_stencil_alpha_state)(pipe_context *, const pipe_depth_stencil_alpha_state *); };
struct AGX_D3D12_OWNER { pipe_context *Context; void *NoDepthDsa; };
static pipe_depth_stencil_alpha_state made;
static int creates;
static bool fail;
static void *create(pipe_context *, const pipe_depth_stencil_alpha_state *s) { if (fail) return nullptr; made = *s; ++creates; return &made; }
@@HELPER@@
int main() {
  pipe_context pipe = {create}; AGX_D3D12_OWNER owner = {&pipe, nullptr}; int application = 0;
  if (draw_depth_stencil(&owner, &application, true) != &application || creates) return 1;
  if (draw_depth_stencil(&owner, &application, false) != &made) return 2;
  if (made.depth_enabled || made.depth_writemask || made.stencil[0] || made.stencil[1]) return 3;
  if (draw_depth_stencil(&owner, &application, false) != &made || creates != 1) return 4;
  if (draw_depth_stencil(&owner, &application, true) != &application) return 5;
  owner.NoDepthDsa = nullptr; fail = true;
  return draw_depth_stencil(&owner, &application, false) ? 6 : 0;
}
'''


class NoDepthView(unittest.TestCase):
    def test_depth_state_is_off_without_a_view_and_returns_with_one(self):
        text = OWNER.read_text()
        self.assertIn('draw_depth_stencil(', text, 'the pipeline depth state reaches a draw without a DSV')
        start = text.index('static void *draw_depth_stencil(')
        helper = text[start:text.index('\n}\n', start) + 3]
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / 'dsa.cpp', Path(tmp) / 'dsa'
            source.write_text(SHIM.replace('@@HELPER@@', helper))
            built = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Werror', str(source), '-o', str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            self.assertEqual(subprocess.run([str(binary)]).returncode, 0)

    def test_the_draw_binds_only_the_chosen_state(self):
        text = OWNER.read_text()
        start = text.index('extern "C" HRESULT AgxD3d12OwnerDraw(')
        draw = text[start:text.index('\n}\n', start)]
        self.assertIn('draw_depth_stencil(owner, graphics->DepthStencil, fb.zsbuf.texture != NULL)', draw)
        self.assertNotIn('bind_depth_stencil_alpha_state(pipe, graphics->DepthStencil)', draw)


if __name__ == '__main__':
    unittest.main()
