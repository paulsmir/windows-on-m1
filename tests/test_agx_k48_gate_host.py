"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3007: the K48 output gate had never run before hardware and refused at its first region on GravityMark's bindings
(root UAV views spanning the rest of 128-256 MiB buffers, over the 96 MiB cap), so the measurement could not return.
This compiles the real agx_d3d12_k48_gate.h on the host against a mocked owner (tests/host/k48_gate_host.cpp: host
memory, memcpy copies, a host model of k48's store sites) and runs the whole gate: arm, the A/ours/B/shadow/C batch, the
file write, then tools/agx_k48_gate.py. GM-sized views must give state 1 then 2 and PASS_SORTED (shadow appends in
reverse order) while the application keeps our outputs; small views the same through the full-capture path; a readback
allocation failure must refuse with reason 2 in the receipt and the verdict must read INCONCLUSIVE, not raise. The
EXP3007 header (b4fcfda92) is compiled too and must reproduce the hardware receipt {3, 0, 0, tag, 0, 0} - the RED.
"""
import pathlib
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_k48_gate as g  # noqa: E402

CXX = shutil.which("c++") or shutil.which("clang++")
HOST = ROOT / "tests/host/k48_gate_host.cpp"
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"


def build(incdir, d):
    exe = d / "h"
    subprocess.run([CXX, "-std=c++17", "-Wall", "-Werror", "-Wno-unused-function", "-I", str(incdir), "-o", str(exe),
                    str(HOST)], check=True, capture_output=True, text=True)
    return exe


def run(exe, d, *args):
    r = subprocess.run([str(exe), str(d)] + list(args), check=True, capture_output=True, text=True).stdout
    receipts = [l.split()[2:] for l in r.splitlines() if l.split()[:2] == ["RECEIPT", "measure-d3d12-k48-gate"]]
    return r, receipts


def mem(out):
    """measure-d3d12-k48-gate-mem receipts: [phase, available MB, three sets KB, held ms] as ints"""
    return [[int(w, 16) for w in l.split()[3:]] for l in out.splitlines()
            if l.split()[:2] == ["RECEIPT", "measure-d3d12-k48-gate-mem"]]


@unittest.skipUnless(CXX, "no host C++ compiler")
class GateHost(unittest.TestCase):
    def setUp(self):
        self.d = pathlib.Path(tempfile.mkdtemp())
        self.exe = build(WINSYS, self.d)

    def verdict(self, d):
        import io
        out = io.StringIO()
        return g.verdict(str(d / "k48gate.bin"), out=out), out.getvalue()

    def test_gm_sized_views_return_a_verdict(self):
        d = self.d / "big"; d.mkdir()
        out, rec = run(self.exe, d, "big")
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        self.assertIn("APP_STATE counter 12 first_slot 1000", out)       # GM continues with our outputs
        v, o = self.verdict(d)
        self.assertEqual(v, "PASS_SORTED", o)
        self.assertIn("windowed True", o)

    def test_exp3015_params_counter_inside_slot_range(self):
        """EXP3015 (K48W 3008, hardware): GM binds slots and counter at the start of their own views (cb[6] = cb[12] = 0),
        so the counter word (55) also lies in the slots window, and the slots UAV changes there once the appended items
        reach slot 55. The mock above assumed separate offsets (2000 / 3000), so the tool never saw two counter
        candidates; on hardware it refused 'counter UAV not found: [3, 4]'. RED with the tool before c2b6c86c7."""
        d = self.d / "g3015"; d.mkdir()
        out, rec = run(self.exe, d, "gm3015")
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        self.assertIn("APP_STATE counter 57 first_slot 1000", out)
        v, o = self.verdict(d)
        self.assertIn("K48_GATE_COUNTER candidates [3, 4] -> counter/flag-only [4]", o)
        self.assertEqual(v, "PASS_SORTED", o)

    def test_sets_freed_before_the_dispatch_returns(self):
        """EXP3015: one pool floor refusal (LowMemoryCondition at a slab growth) in the gate run, with the three
        readback sets (3 x 24.07 MB) held from the gate dispatch to a later dispatch (~4.1 s between the hardware
        receipts). The gate now waits for its batch once, writes the file and frees the sets before returning; the
        available-memory line is logged before allocating, after allocating and after freeing. RED with the 33d3ede6c
        header: the sets are still live when the gate returns."""
        d = self.d / "sync"; d.mkdir()
        out, rec = run(self.exe, d, "gm3015")
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        self.assertIn("AFTER_GATE live 0", out)
        m = mem(out)
        self.assertEqual([x[0] for x in m], [0, 1, 2], out)
        self.assertEqual(m[0][1], 1053)   # EXP3020: the gate refused here with the 4096 MB floor (57787f3ec)
        self.assertEqual(m[1][2], m[0][2])
        self.assertEqual(self.verdict(d)[0], "PASS_SORTED")

    def test_33d3ede6c_header_holds_the_sets_past_the_dispatch(self):
        old = subprocess.run(["git", "-C", str(ROOT), "show", "33d3ede6c:drivers/apple-agx/mesa/winsys/agx_d3d12_k48_gate.h"],
                             capture_output=True)
        if old.returncode:
            self.skipTest("33d3ede6c not in this checkout")
        inc = self.d / "old3008"; inc.mkdir()
        (inc / "agx_d3d12_k48_gate.h").write_bytes(old.stdout)
        shutil.copy(WINSYS / "agx_d3d12_k48_gate_windows.h", inc)
        exe = build(inc, inc)
        d = self.d / "old3008run"; d.mkdir()
        out, rec = run(exe, d, "gm3015")
        self.assertNotIn("AFTER_GATE live 0", out)
        self.assertIn("AFTER_POLL live 0", out)

    def test_57787f3ec_header_refuses_at_the_exp3020_level(self):
        """EXP3020 (K48W2F, hardware): receipt {3, 10, 016f3600, 97efffb3, 6, 0x41d} = refused at 1053 MB available by
        the 4096 MB floor; inside GM available memory is ~1 GB. RED with the 57787f3ec header, GREEN now."""
        old = subprocess.run(["git", "-C", str(ROOT), "show", "57787f3ec:drivers/apple-agx/mesa/winsys/agx_d3d12_k48_gate.h"],
                             capture_output=True)
        if old.returncode:
            self.skipTest("57787f3ec not in this checkout")
        inc = self.d / "old3013"; inc.mkdir()
        (inc / "agx_d3d12_k48_gate.h").write_bytes(old.stdout)
        shutil.copy(WINSYS / "agx_d3d12_k48_gate_windows.h", inc)
        exe = build(inc, inc)
        d = self.d / "old3013run"; d.mkdir()
        out, rec = run(exe, d, "gm3015")
        self.assertEqual((rec[0][1], rec[0][5], rec[0][6]), ("00000003", "00000006", f"{1053:08x}"), out)

    def test_steps_receipt_times_each_phase_from_a_staged_copy(self):
        """EXP3022: held 4240 ms with ~4.04 s uninstrumented. The finish copies each set into a cached heap buffer and
        writes / hashes from it; measure-d3d12-k48-gate-steps {map, copy, write, hash, free us, staged} times each step."""
        d = self.d / "steps"; d.mkdir()
        out, rec = run(self.exe, d, "gm3015")
        steps = [l.split()[3:] for l in out.splitlines() if l.split()[:2] == ["RECEIPT", "measure-d3d12-k48-gate-steps"]]
        self.assertEqual(len(steps), 1, out)
        self.assertEqual(len(steps[0]), 6)
        self.assertEqual(steps[0][5], "00000001")       # staged
        self.assertEqual(self.verdict(d)[0], "PASS_SORTED")

    def test_deferred_write_when_the_synchronised_read_fails(self):
        d = self.d / "noread"; d.mkdir()
        out, rec = run(self.exe, d, "gm3015", "noread")
        self.assertNotIn("AFTER_GATE live 0", out)
        self.assertIn("AFTER_POLL live 0", out)
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        self.assertEqual(self.verdict(d)[0], "PASS_SORTED")

    def test_low_memory_refuses_before_allocating(self):
        d = self.d / "lowmem"; d.mkdir()
        out, rec = run(self.exe, d, "gm3015", "lowmem")
        self.assertEqual(len(rec), 1, out)
        self.assertEqual((rec[0][1], rec[0][5], rec[0][6]), ("00000003", "00000006", f"{300:08x}"))
        self.assertIn("AFTER_GATE live 0", out)
        self.assertEqual([x[0] for x in mem(out)], [0], out)
        self.assertIn("APP_STATE counter 57", out)   # ours ran alone
        self.assertEqual(self.verdict(d)[0], "INCONCLUSIVE")

    def test_small_views_full_capture(self):
        d = self.d / "small"; d.mkdir()
        out, rec = run(self.exe, d, "small")
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        v, o = self.verdict(d)
        self.assertEqual(v, "PASS_SORTED", o)
        self.assertIn("windowed False", o)

    def test_refusal_names_reason_and_verdict_is_inconclusive(self):
        d = self.d / "nr"; d.mkdir()
        out, rec = run(self.exe, d, "big", "noreadback")
        self.assertEqual(len(rec), 1, out)
        self.assertEqual((rec[0][0], rec[0][1], rec[0][5]), ("0x80004005", "00000003", "00000002"))
        v, o = self.verdict(d)
        self.assertEqual(v, "INCONCLUSIVE")
        self.assertIn("no gate file", o)

    def test_exp3007_header_reproduces_the_refusal(self):
        old = subprocess.run(["git", "-C", str(ROOT), "show", "b4fcfda92:drivers/apple-agx/mesa/winsys/agx_d3d12_k48_gate.h"],
                             capture_output=True)
        if old.returncode:
            self.skipTest("b4fcfda92 not in this checkout")
        inc = self.d / "old"; inc.mkdir()
        (inc / "agx_d3d12_k48_gate.h").write_bytes(old.stdout)
        exe = build(inc, inc)
        d = self.d / "oldrun"; d.mkdir()
        out, rec = run(exe, d, "big")
        self.assertEqual(rec, [["0x80004005", "00000003", "00000000", "00000000", "97efffb3", "00000000", "00000000"]], out)


if __name__ == "__main__":
    unittest.main()
