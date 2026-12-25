"""D3D-H6: D3D10/11 out-of-bounds buffer semantics on the projected Asahi driver.

Microsoft's rules (investigation/analysis/D3D-H6-buffer-robustness.md):
constant-buffer reads past the bound size, or from a slot with nothing
bound, return 0 (D3D11.3 functional spec 7.5); ld_raw / ld_structured on a
UAV return 0 for each out-of-bounds 32-bit component and read the in-bounds
ones; store_raw / store_structured write only the in-bounds components;
atomics out of bounds write nothing; out-of-bounds vertex fetch returns 0
with the format's defaults (8.19.2).

Invariants caught:
- the D3D UMD's device context was created with flags 0, so Asahi lowered
  no constant-buffer or UAV bound at all: an application's out-of-bounds
  index read or wrote whatever GPU memory followed the buffer (or faulted);
- Asahi's GL lowering, the only one it has, returns the buffer's first
  element for an out-of-bounds load (D3D: 0), drops a whole store whose
  last component is out of bounds (D3D: write the in-bounds part) and
  clamps vertex fetch to element 0 (D3D: 0);
- an unbound constant-buffer slot kept the base and size of the buffer last
  bound there in the batch (or base 0: a GPU fault once the load is
  clamped to offset 0);
- the OpenGL ICD keeps the robustness its contexts ask for.

The lowering is run on host NIR (the host Mesa build the UMD's Mesa is cut
from, 9aa1215f) with constant sizes and folded; the projection checks run
the real projection prepare-only.  Both skip where the trees are absent.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import function_body, local_tree, project
from test_dxbc_to_nir import host_flags

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
DXBC = ROOT / "drivers/apple-agx/mesa/dxbc"
FIXTURE = ROOT / "tests/d3d_buffer_robustness_fixture.c"


class D3dBufferAccessLowering(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = local_tree("accelerated-desktop-ad03", "mesa-build")
        mesa = local_tree("reference", "mesa")
        if not build or not mesa:
            raise unittest.SkipTest("host Mesa build not available")
        cls.tmp = tempfile.TemporaryDirectory(prefix="d3d-robustness-")
        binary = Path(cls.tmp.name) / "d3d_buffer_robustness_fixture"
        source = (DXBC / "dxbc_to_nir.c").read_text()
        (Path(cls.tmp.name) / "mark_root_views.inc").write_text(
            source[source.index("static bool\ndxbc_nir_mark_root_view("):source.index("bool\ndxbc_nir_move_constant_buffer(")])
        libs = [build / p for p in (
            "src/asahi/compiler/libasahi_compiler.a", "src/asahi/isa/libagx2_disasm.a",
            "src/asahi/layout/libasahi_layout.a", "src/compiler/nir/libnir.a",
            "src/compiler/libcompiler.a", "src/util/libmesa_util.a",
            "src/util/libmesa_util_simd.a", "src/c11/impl/libmesa_util_c11.a",
            "src/util/blake3/libblake3.a")]
        built = subprocess.run([os.environ.get("CC", "clang"), "-std=c11",
                                "-Werror=implicit-function-declaration",
                                *host_flags(build), "-I", str(build / "src/asahi"),
                                "-I", str(mesa / "src/asahi"), "-I", str(WINSYS), "-I", str(DXBC), "-I", cls.tmp.name, str(FIXTURE),
                                "-o", str(binary), *map(str, libs),
                                "-L/opt/homebrew/opt/zstd/lib", "-lzstd", "-lz", "-lpthread"],
                               capture_output=True, text=True)
        if built.returncode:
            cls.tmp.cleanup()
            raise AssertionError("fixture build failed:\n" + built.stderr[-4000:])
        run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
        if run.returncode:
            cls.tmp.cleanup()
            raise AssertionError("fixture failed:\n" + run.stdout + run.stderr[-4000:])
        cls.results = {}
        for line in run.stdout.splitlines():
            name, _, rest = line.partition(" ")
            cls.results[name] = rest.split()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def expect(self, cases):
        for name, expected in cases.items():
            with self.subTest(case=name):
                self.assertEqual(self.results.get(name), expected.split())

    def test_constant_buffer_reads_past_the_bound_size_return_zero(self):
        self.expect({
            "ubo_in_bounds": "load_ubo@16 load_ubo@20 load_ubo@24 load_ubo@28",
            "ubo_past_end": "0 0 0 0",
            "ubo_unbound": "0 0 0 0",
            "ubo_wrapping_offset": "0 0 0 0"})

    def test_uav_loads_return_zero_for_each_out_of_bounds_component(self):
        self.expect({
            "ssbo_load_in_bounds": "load_ssbo@0 load_ssbo@4 load_ssbo@8 load_ssbo@12",
            "ssbo_load_partial": "load_ssbo@8 load_ssbo@12 0 0",
            "ssbo_load_past_end": "0 0",
            "ssbo_load_unbound": "0",
            "ssbo_load_wrapping_offset": "0 0"})

    def test_uav_stores_write_only_the_in_bounds_components(self):
        self.expect({
            "ssbo_store_in_bounds": "stores 0x4",
            "ssbo_store_partial": "stores 8x1 12x1",
            "ssbo_store_past_end": "stores",
            "ssbo_store_masked_partial": "stores 4x1",
            "ssbo_store_wrapping_offset": "stores"})

    def test_uav_loads_are_exact_for_every_size(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? RC74: the AGX
        # backend waits for every outstanding load at the end of a block
        # (agx_insert_waits.c), so the D3D-H6 form (an if/else around each
        # UAV load) serialised every UAV read of a shader. A lone scalar or
        # vec2 load keeps the straight-line per-component form; RC109 puts
        # a lone vec3 or vec4 (a run saving at least two load instructions)
        # behind one whole-in-bounds test, the vector load on one side and
        # the per-component form on the other. Both must keep D3D's
        # per-component rule: for 1-4 components at each offset 0..24 and
        # each bound size 0..28, an in-bounds component reads its own dword
        # and an out-of-bounds one is 0. ifs counts the lowered (unfolded)
        # code: 7 offsets x 8 sizes x the two vector widths.
        self.expect({"ssbo_load_sweep": "wrong 0 ifs 112"})

    def test_a_run_of_uav_loads_is_exact_for_every_size(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? RC109 tests a run
        # of loads together (a vec4 at 0 and a vec2 at 24 of one buffer, a
        # vec4 at 8 of another: one if). For every bound size 0..36 each
        # load must still read exactly its in-bounds components: the whole
        # loads when the test holds, else the per-component path of each.
        self.expect({"ssbo_load_run_sweep": "wrong 0 ifs 10"})

    def test_a_run_ends_at_a_dependent_address_and_at_a_store(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? RC109: a load
        # whose address comes from the run's values cannot be tested with
        # them (the test would use a value defined inside the run), and a
        # load must not move across a store. A (vec4 at 0) and B (vec2 at
        # 16) form one run; C (address from A and B) starts the next, which
        # D (vec4 at 32) joins; the store ends it; E (vec4 at 48) is a run of
        # its own: 3 ifs plus the store's 5 (RC74), and after folding with a
        # 64-byte bound only C's run keeps its test (1), so D, tested with
        # C, stays a phi of its two forms (?); A, B and E read their dwords.
        self.expect({"run_bounds": "8 1 load_ssbo@0 load_ssbo@4 load_ssbo@8 load_ssbo@12 "
                                   "load_ssbo@16 load_ssbo@20 ? ? ? ? "
                                   "load_ssbo@48 load_ssbo@52 load_ssbo@56 load_ssbo@60"})

    def test_consecutive_uav_stores_write_exactly_their_in_bounds_parts(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? RC74 tests a run
        # of consecutive stores together (one branch when all are in bounds).
        # Each store must still write exactly its in-bounds components for
        # every bound size 0..36 (a Store4 at 0 and a Store2 at 24).
        self.expect({"ssbo_store_run_sweep": "wrong 0"})

    def test_root_descriptor_accesses_stay_whole_and_unchecked(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? RC75: D3D12 root
        # CBVs/UAVs have no size (Resource Binding spec: "no size parameter
        # in root descriptors defining where out of bounds behavior would
        # kick in"), yet every access was bounds-checked against the heap's
        # end and split per component: GravityMark's heaviest kernel
        # (bdb1944a, 84% of its compute instruction work) compiles to 5660
        # AGX instructions checked, 4161 unchecked. An access marked
        # ACCESS_IN_BOUNDS must keep its vector form (2 loads, 1 store), the
        # two checked stores keep their own tests (an if/else with one if per
        # component each, 1 store
        # kept + 4 per-component stores each), and no checked store may move
        # across the root store.
        self.expect({"root_views": "2 1 10 10 ordered"})

    def test_the_marking_reports_the_slots_left_unchecked(self):
        # WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? An unbound shader
        # buffer is Asahi's 16-byte sink inside the batch's own pool: an
        # unchecked store past it corrupts the driver's memory. The call is
        # dropped by this report, so a missed slot is a corruption and a slot
        # the shader does not access drops a valid call.
        self.expect({"marked_slots": "1 2 20005 0 2 20005 0 0"})

    def test_atomics_are_left_to_the_gl_lowering(self):
        # nir_lower_robust_access predicates them (nothing written, result 0)
        self.expect({"ssbo_atomic": "kept"})


class D3dBufferRobustnessProjection(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="d3d-robustness-projection-")
        out = project(Path(cls.tmp.name) / "out")
        if out is None:
            cls.tmp.cleanup()
            raise unittest.SkipTest("reference Mesa tree not available")
        asahi = out / "src/gallium/drivers/asahi"
        cls.state = (asahi / "agx_state.c").read_text()
        cls.state_h = (asahi / "agx_state.h").read_text()
        cls.pipe = (asahi / "agx_pipe.c").read_text()
        cls.uniforms = (asahi / "agx_uniforms.c").read_text()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_the_d3d_device_context_is_robust_with_d3d_semantics(self):
        context = self.state_h[self.state_h.index("struct agx_context {"):]
        context = context[:context.index("\n};")]
        self.assertTrue(re.search(r"\n   bool windows_d3d_robust;", context),
                        "struct agx_context has no windows_d3d_robust")
        body = function_body(self.pipe, "agx_create_context")
        upstream = body.index("ctx->robust = (flags & PIPE_CONTEXT_ROBUST_BUFFER_ACCESS);")
        flag = re.search(r"ctx->windows_d3d_robust = \w+ && \w+->D3dRobustness;", body)
        self.assertTrue(flag and flag.start() > upstream, "D3D flag not taken from the backend")
        self.assertRegex(body[flag.end():], r"if \(ctx->windows_d3d_robust\)\s+ctx->robust = true;")

    def test_vertex_fetch_uses_the_d3d_robustness_level(self):
        body = function_body(self.state, "agx_update_vs")
        self.assertTrue(re.search(r"\.prolog\.vs\.robustness\.level =\s+"
                               r"ctx->windows_d3d_robust \? AGX_ROBUSTNESS_D3D :\s+"
                                  r"ctx->robust \? AGX_ROBUSTNESS_GL : AGX_ROBUSTNESS_DISABLED,",
                                  body), "vertex fetch robustness level")

    def test_d3d_shaders_get_the_d3d_buffer_lowering_before_the_gl_one(self):
        self.assertTrue('#include "agx_win32_d3d_robustness.h"' in self.state,
                        "agx_state.c does not include the D3D lowering")
        calls = re.findall(r"\bagx_shader_initialize\(([^;]*)\);", self.state)
        self.assertEqual(len(calls), 2)
        for call in calls:
            self.assertRegex(call, r"ctx->robust,\s*ctx->windows_d3d_robust$")
        # The passes are in a function of their own since the pass store; both
        # levels reach it, at creation and when it runs them late.
        self.assertRegex(function_body(self.state, "agx_shader_initialize"),
                         r"agx_win32_shader_passes\(dev, so, nir, support_lod_bias, robust, d3d_robust\);")
        self.assertRegex(function_body(self.state, "agx_win32_shader_passes_again"),
                         r"AGX_WIN32_PASS_ROBUST,\s*so->windows_passes & AGX_WIN32_PASS_D3D\);")
        body = function_body(self.state, "agx_win32_shader_passes")
        d3d = re.search(r"if \(d3d_robust\)\s+NIR_PASS\(_, nir, agx_win32_lower_d3d_buffer_access\);", body)
        gl = re.search(r"NIR_PASS\(_, nir, nir_lower_robust_access,\s+d3d_robust \? "
                       r"agx_win32_should_lower_robustness_d3d : should_lower_robustness,\s+&robust\);",
                       body)
        self.assertTrue(d3d and gl and d3d.end() < gl.start(), "D3D lowering order")
        self.assertFalse(re.search(r"[^:] should_lower_robustness, &robust\);", body),
                         "the upstream GL-only call remains")
        flt = function_body(self.state, "agx_win32_should_lower_robustness_d3d")
        handled = re.search(r"case nir_intrinsic_load_ubo:\s+case nir_intrinsic_load_ssbo:\s+"
                            r"case nir_intrinsic_store_ssbo:\s+return false;", flt)
        self.assertTrue(handled, "D3D filter leaves UBO/SSBO loads and stores to the GL lowering")
        self.assertRegex(flt, r"const bool robust = true;[\s\S]*return should_lower_robustness\(intr, &robust\);")

    def test_unbound_constant_buffers_read_the_zero_page(self):
        body = function_body(self.uniforms, "agx_set_cbuf_uniforms")
        bound = body.index("u_foreach_bit(cb, st->cb_mask)")
        d3d = body.index("if (batch->ctx->windows_d3d_robust)")
        self.assertGreater(d3d, bound, "unbound slots must be rewritten after the bound ones")
        tail = body[d3d:]
        self.assertIn("for (unsigned cb = 0; cb < PIPE_MAX_CONSTANT_BUFFERS; ++cb)", tail)
        self.assertRegex(tail, r"!\(st->cb_mask & BITFIELD_BIT\(cb\)\) \|\| !st->cb\[cb\]\.buffer")
        self.assertRegex(tail, r"unif->ubo_base\[cb\] = zero->va->addr;\s+unif->ubo_size\[cb\] = 0;")
        self.assertIn("agx_device(batch->ctx->base.screen)->zero_bo", tail)


class D3dBufferRobustnessOwners(unittest.TestCase):
    def test_only_the_d3d_umd_asks_for_d3d_semantics(self):
        header = (WINSYS / "agx_win32_asahi_bo.h").read_text()
        backend = header[header.index("typedef struct {\n  struct agx_device *Native;"):]
        self.assertIn("  int D3dRobustness;", backend[:backend.index("} AGX_WIN32_ASAHI_BACKEND;")])
        device = (WINSYS / "agx_d3d10_windows.cpp").read_text()
        create = function_body(device, "HRESULT AgxD3d10WindowsCreateDevice")
        flag = create.index("owner->Backend.D3dRobustness=1;")
        self.assertLess(flag, create.index("AgxWin32AsahiScreenCreateForWindows(&owner->Backend"))
        icd = (ROOT / "drivers/apple-agx/windows/icd/agx_wgl_icd.cpp").read_text()
        self.assertNotIn("D3dRobustness", icd)


if __name__ == "__main__":
    unittest.main()
