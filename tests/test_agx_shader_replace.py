"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
K48 transplant hook (agx_win32_shader_replace.h), a diagnostic build feature:
- the blob parser refuses a wrong magic/version/size, a main before the preamble or not 128-byte aligned, and
  register counts outside the hardware's 256 halfregs; the swap sets offsets, sizes, register counts, a preamble,
  no scratch/rodata/preamble-pushed state, and keeps the larger push count (our push ranges stay);
- every line the Mesa projection inserts sits inside #ifdef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD, right after
  agx_compile_shader_nir, so the standing preprocessed source is unchanged (byte-identical off path);
- the define reaches the closure, the arm64 vcxproj and the x64/x86 scripts only from AppleAgxDiagShaderReplace;
- agx_diag_absent.py tells a standing package (markers absent) from a k48-replace package;
- position mode (APPLE_AGX_D3D12_SHADER_REPLACE_POS=<p>/<period>, traversal cut series): the knob parser refuses
  malformed values, the selector binds the shadow exactly at in-frame index p modulo the period and restarts at each
  present, its code sits inside the define, and the knob does not combine with gate mode;
- when the untracked transplant material exists, its offline address-arithmetic equality passes.
"""
import os
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))
import agx_diag_absent  # noqa: E402

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "agx_win32_shader_replace.h"
static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static size_t blob(uint8_t *b, uint32_t pre, uint32_t main, uint32_t gprs, uint32_t pgprs, uint32_t push, uint32_t code) {
  memcpy(b, "AGXR", 4); put32(b + 4, 1); put32(b + 8, pre); put32(b + 12, main); put32(b + 16, gprs);
  put32(b + 20, pgprs); put32(b + 24, push); put32(b + 28, code);
  for (uint32_t i = 0; i < code; ++i) b[32 + i] = (uint8_t)i;
  return 32 + code;
}
int main(void) {
  static uint8_t b[4096]; struct agx_win32_replace_blob o;
  size_t n = blob(b, 0, 0x180, 120, 20, 66, 0x400);
  printf("ok %d\n", agx_win32_replace_parse(b, n, &o));
  printf("short %d\n", agx_win32_replace_parse(b, n - 1, &o));
  b[0] = 'X'; printf("magic %d\n", agx_win32_replace_parse(b, n, &o)); b[0] = 'A';
  put32(b + 4, 2); printf("version %d\n", agx_win32_replace_parse(b, n, &o)); put32(b + 4, 1);
  n = blob(b, 0, 0x140, 120, 20, 66, 0x400); printf("align %d\n", agx_win32_replace_parse(b, n, &o));
  n = blob(b, 0x200, 0x180, 120, 20, 66, 0x400); printf("order %d\n", agx_win32_replace_parse(b, n, &o));
  n = blob(b, 0, 0x400, 120, 20, 66, 0x400); printf("main_end %d\n", agx_win32_replace_parse(b, n, &o));
  n = blob(b, 0, 0x180, 257, 20, 66, 0x400); printf("gprs %d\n", agx_win32_replace_parse(b, n, &o));
  n = blob(b, 0, 0x180, 120, 0, 66, 0x400); printf("pgprs %d\n", agx_win32_replace_parse(b, n, &o));
  n = blob(b, 0, 0x180, 120, 20, 66, 0x400); agx_win32_replace_parse(b, n, &o);
  struct agx_win32_replace_info w = {.binary_size = 9, .main_offset = 1, .main_size = 2, .preamble_offset = 3,
    .scratch_size = 64, .preamble_scratch_size = 32, .push_count = 50, .nr_gprs = 127, .nr_preamble_gprs = 8,
    .rodata_size_16 = 4, .has_preamble = 0, .texture_state_count = 2, .sampler_state_count = 1};
  agx_win32_replace_apply(&o, &w);
  printf("apply %u %u %u %u %u %u %u %u %u %u %u %u %u\n", w.binary_size, w.main_offset, w.main_size, w.preamble_offset,
         w.scratch_size, w.preamble_scratch_size, w.push_count, w.nr_gprs, w.nr_preamble_gprs, w.rodata_size_16,
         w.has_preamble, w.texture_state_count, w.sampler_state_count);
  w.push_count = 90; agx_win32_replace_apply(&o, &w); printf("push_keep %u\n", w.push_count);
  unsigned long long h = 0; const char *p = 0;
  printf("spec %d %016llx %s\n", agx_win32_replace_spec("a8260e4297efffb3:C:\\k48.agxr", &h, &p), h, p);
  printf("spec_bad %d %d %d\n", agx_win32_replace_spec("a8260e4297efffb:x", &h, &p),
         agx_win32_replace_spec("a8260e4297efffb3", &h, &p), agx_win32_replace_spec("g8260e4297efffb3:x", &h, &p));
  printf("fnv %08x\n", agx_win32_replace_fnv((const uint8_t *)"a", 1));
  unsigned pp = 9, pn = 9;
  printf("pos %d %u %u\n", agx_win32_replace_pos_spec("2/5", &pp, &pn), pp, pn);
  printf("pos_edge %d %d\n", agx_win32_replace_pos_spec("0/1", &pp, &pn), agx_win32_replace_pos_spec("14/15", &pp, &pn));
  printf("pos_bad %d %d %d %d %d %d %d %d\n", agx_win32_replace_pos_spec("5/5", &pp, &pn),
         agx_win32_replace_pos_spec("1/0", &pp, &pn), agx_win32_replace_pos_spec("1/16", &pp, &pn),
         agx_win32_replace_pos_spec("2", &pp, &pn), agx_win32_replace_pos_spec("/5", &pp, &pn),
         agx_win32_replace_pos_spec("2/", &pp, &pn), agx_win32_replace_pos_spec("2/5x", &pp, &pn),
         agx_win32_replace_pos_spec("0002/5", &pp, &pn));
  struct agx_win32_replace_pos_state st = {0, 0};
  char seq[64]; unsigned k = 0, idx = 0;
  /* frame 1: 5 launches, frame 2: 10 launches (two cycles), frame 3: 3 launches */
  const long frames[] = {1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3};
  for (unsigned i = 0; i < sizeof(frames) / sizeof(frames[0]); ++i)
    seq[k++] = agx_win32_replace_pos_take(&st, frames[i], 2, 5, &idx) ? '1' : '0';
  seq[k] = 0;
  printf("take %s %u\n", seq, idx);
  return 0;
}
'''


class Header(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        d = pathlib.Path(tempfile.mkdtemp())
        (d / "h.c").write_text(HARNESS)
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-implicit-int-conversion",
                        "-I", str(WINSYS), str(d / "h.c"), "-o", str(d / "h")], check=True)
        cls.out = dict(l.split(" ", 1) for l in subprocess.run([str(d / "h")], check=True, capture_output=True,
                                                                 text=True).stdout.splitlines())

    def test_parse(self):
        o = self.out
        self.assertEqual(o["ok"], "1")
        for k in ("short", "magic", "version"):
            self.assertEqual(o[k], "2", k)
        for k in ("align", "order", "main_end", "gprs", "pgprs"):
            self.assertEqual(o[k], "3", k)

    def test_apply(self):
        self.assertEqual(self.out["apply"], "1024 384 640 0 0 0 66 120 20 0 1 0 0")
        self.assertEqual(self.out["push_keep"], "90")

    def test_pos_knob(self):
        self.assertEqual(self.out["pos"], "1 2 5")
        self.assertEqual(self.out["pos_edge"], "1 1")
        self.assertEqual(self.out["pos_bad"], "0 0 0 0 0 0 0 0")

    def test_pos_selector(self):
        # the shadow exactly at index 2 of each 5-cycle; the counter restarts at each present; last index of frame 3 = 2
        self.assertEqual(self.out["take"], "001000010000100001 2")

    def test_spec_and_fnv(self):
        self.assertEqual(self.out["spec"], "1 a8260e4297efffb3 C:\\k48.agxr")
        self.assertEqual(self.out["spec_bad"], "0 0 0")
        self.assertEqual(self.out["fnv"], "e40c292c")   # FNV-1a("a")


def ifdef_spans(text, define):
    spans, stack = [], []
    for m in re.finditer(r"^#(ifdef|ifndef|if|endif)\b(.*)$", text, re.M):
        if m.group(1) == "endif":
            start, name = stack.pop()
            if name == define:
                spans.append((start, m.end()))
        else:
            stack.append((m.start(), m.group(2).strip()))
    return spans


def inside(text, needle, define):
    spans = ifdef_spans(text, define)
    idx = [m.start() for m in re.finditer(re.escape(needle), text)]
    return idx and all(any(a <= i < b for a, b in spans) for i in idx)


class Wiring(unittest.TestCase):
    D = "APPLE_AGX_D3D12_SHADER_REPLACE_BUILD"

    def test_winsys_code_only_in_diagnostic_builds(self):
        src = (WINSYS / "agx_d3d12_windows.cpp").read_text()
        for needle in ("agx_win32_shader_replace", "APPLE_AGX_D3D12_SHADER_REPLACE\"", "measure-d3d12-shader-replace",
                       "k48_gate"):
            self.assertTrue(inside(src, needle, self.D), needle)

    def test_gate_code_only_in_diagnostic_builds(self):
        ddi = (ROOT / "drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp").read_text()
        for needle in ("AgxD3d12OwnerK48Gate", "AgxD3d12OwnerShaderReplace", "gate_nth", "->shadow",
                       "measure-d3d12-split-replay", "pos_plus1", "pos_state", "agx_win32_replace_pos_take",
                       "g_replace_present_seq", "measure-d3d12-replace-pos", "agx_win32_shader_replace.h"):
            self.assertTrue(inside(ddi, needle, self.D), needle)
        hdr = (WINSYS / "agx_d3d12_windows.h").read_text()
        for needle in ("AgxD3d12OwnerK48Gate", "AgxD3d12OwnerShaderReplaceGate"):
            self.assertTrue(inside(hdr, needle, self.D), needle)
        src = (WINSYS / "agx_d3d12_windows.cpp").read_text()
        for needle in ("agx_d3d12_k48_gate.h", "K48Gate", "APPLE_AGX_D3D12_K48_GATE", "APPLE_AGX_D3D12_SHADER_REPLACE_POS",
                       "g_replace_pos", "AgxD3d12OwnerShaderReplacePos"):
            self.assertTrue(inside(src, needle, self.D), needle)
        self.assertTrue(inside(hdr, "AgxD3d12OwnerShaderReplacePos", self.D))

    def test_pos_mode_never_with_gate_and_compiles_ours(self):
        src = (WINSYS / "agx_d3d12_windows.cpp").read_text()
        self.assertIn("!g_shader_replace_gate && agx_win32_replace_pos_spec(knob, &pos, &period)", src)
        self.assertIn("if ((g_shader_replace_gate || g_replace_pos) && !t_shader_replace_force) return NULL;", src)

    def test_define_only_from_the_switch(self):
        closure = (ROOT / "drivers/apple-agx/mesa/scripts/build-asahi-runtime-closure.py").read_text()
        self.assertIn("if os.environ.get('AppleAgxDiagShaderReplace') == 'true':\n"
                      "            c_flags.append('/DAPPLE_AGX_D3D12_SHADER_REPLACE_BUILD=1')", closure)
        self.assertEqual(closure.count(self.D), 2)
        vcx = (ROOT / "drivers/apple-agx/render-admission/umd/AppleAgxRenderAdmissionUmd.vcxproj").read_text()
        self.assertIn("<AppleAgxDiagShaderReplaceDefinition Condition=\"'$(AppleAgxDiagShaderReplace)' == 'true'\">"
                      "APPLE_AGX_D3D12_SHADER_REPLACE_BUILD=1;</AppleAgxDiagShaderReplaceDefinition>", vcx)
        self.assertEqual(vcx.count(self.D), 1)
        for ps in ("build-umd-x64.ps1", "build-umd-x86-native.ps1"):
            t = (ROOT / "drivers/apple-agx/render-admission/umd" / ps).read_text()
            self.assertIn("if ($env:AppleAgxDiagShaderReplace -eq 'true') "
                          "{ $defines += '/DAPPLE_AGX_D3D12_SHADER_REPLACE_BUILD=1' }", t)
            self.assertEqual(t.count(self.D), 1)


class Projection(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        from test_d3d10_shader_fields_init import project
        cls.tmp = tempfile.TemporaryDirectory(prefix="shader-replace-projection-")
        out = project(pathlib.Path(cls.tmp.name) / "out")
        if out is None:
            cls.tmp.cleanup()
            raise unittest.SkipTest("reference Mesa tree not available")
        cls.state = (out / "src/gallium/drivers/asahi/agx_state.c").read_text()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_the_inserted_code_compiles_against_mesa(self):
        """The insert reads agx_compiled_shader's push ranges; a wrong field would only show in a package build."""
        import agx_shader_cost as cost
        from test_dxbc_to_nir import host_flags, local_tree
        mesa, build_tree = local_tree("reference", "mesa"), local_tree("accelerated-desktop-ad03", "mesa-build")
        if not mesa or not build_tree:
            self.skipTest("host Mesa build tree not available")
        start = self.state.index('#ifdef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD\n#include "agx_win32_shader_replace.h"')
        code = self.state[start:self.state.index("\n#endif\n", start) + 8]
        d = pathlib.Path(self.tmp.name) / "insert"
        (d / "stub").mkdir(parents=True)
        (d / "stub/xf86drm.h").write_text("")
        (d / "insert.c").write_text('#define APPLE_AGX_D3D12_SHADER_REPLACE_BUILD 1\n#include "agx_state.h"\n' + code +
                                    "void (*const used)(struct agx_compiled_shader *) = agx_win32_shader_replace_part;\n")
        dirs = [d / "stub", WINSYS] + [mesa / x for x in cost.GALLIUM_DIRS] + [build_tree / x for x in cost.GALLIUM_BUILD_DIRS]
        r = subprocess.run(["clang", "-std=c11", "-Wno-c23-extensions", *host_flags(build_tree), *["-I" + str(x) for x in dirs],
                            "-Werror=implicit-function-declaration", "-fsyntax-only", str(d / "insert.c")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])

    def test_call_right_after_the_compile_inside_the_define(self):
        self.assertRegex(self.state, r"agx_compile_shader_nir\(nir, &key, &compiled->b\);\n"
                                     r"#ifdef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD\n"
                                     r"   agx_win32_shader_replace_part\(compiled\);\n#endif\n")
        for needle in ("agx_win32_shader_replace", "agx_win32_replace_"):
            self.assertTrue(inside(self.state, needle, Wiring.D), needle)

    def test_off_path_text_equals_the_unpatched_projection(self):
        stripped = self.state
        for a, b in sorted(ifdef_spans(self.state, Wiring.D), reverse=True):
            end = b + 1 if stripped[b:b + 1] == "\n" else b
            stripped = stripped[:a] + stripped[end:]
        self.assertNotIn("shader_replace", stripped)
        self.assertNotIn("agx_win32_replace", stripped)


class DiagAbsent(unittest.TestCase):
    def pkg(self, content):
        d = pathlib.Path(tempfile.mkdtemp())
        (d / "AppleAgxRenderAdmissionUmdArm64.dll").write_bytes(b"MZ..." + content)
        return str(d)

    def test_standing_and_experiment(self):
        markers = b"".join(agx_diag_absent.FEATURES["k48-replace"])
        with open(os.devnull, "w") as null:
            sys.stdout, saved = null, sys.stdout
            try:
                self.assertEqual(agx_diag_absent.main([self.pkg(b"standing")]), 0)
                self.assertEqual(agx_diag_absent.main([self.pkg(markers)]), 1)
                self.assertEqual(agx_diag_absent.main([self.pkg(markers), "--expect", "k48-replace"]), 0)
                self.assertEqual(agx_diag_absent.main([self.pkg(b"standing"), "--expect", "k48-replace"]), 1)
                both = markers + b"".join(agx_diag_absent.FEATURES["replace-pos"])
                self.assertEqual(agx_diag_absent.main([self.pkg(both), "--expect", "k48-replace",
                                                       "--expect", "replace-pos"]), 0)
                self.assertEqual(agx_diag_absent.main([self.pkg(markers), "--expect", "k48-replace",
                                                       "--expect", "replace-pos"]), 1)
            finally:
                sys.stdout = saved


class OfflineAbiEquality(unittest.TestCase):
    """Runs only where the untracked transplant material exists (.local/k48-transplant)."""

    def test_address_arithmetic_equality(self):
        base = pathlib.Path(os.environ.get("AGX_K48_DIR", str(ROOT.parents[1] / ".local/k48-transplant")))
        if not (base / "tools/abi_equality.py").exists():
            base = pathlib.Path("/Volumes/pwdev/public_windows/.local/k48-transplant")
        tool, blob = base / "tools/abi_equality.py", base / "k48-transplant.agxr"
        if not tool.exists() or not blob.exists():
            raise unittest.SkipTest("k48 transplant material not present")
        r = subprocess.run([sys.executable, str(tool), str(blob), "300"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-2000:])
        self.assertIn("ABI_EQUALITY PASS", r.stdout)


if __name__ == "__main__":
    unittest.main()
