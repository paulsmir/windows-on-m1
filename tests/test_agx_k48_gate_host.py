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
    receipts = [l.split()[2:] for l in r.splitlines() if l.startswith("RECEIPT measure-d3d12-k48-gate")]
    return r, receipts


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
