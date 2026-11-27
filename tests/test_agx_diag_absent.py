"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A standing candidate must carry no diagnostic feature (C84 ingress, K48 replace/gate, WICDUMP) and no removed experiment
plumbing (the C4 Wom1TaCoreMask switch, the B19 APPLE_AGX_D3D12_CONFORMANCE word); KMD registry names are UTF-16LE in the
.sys, so a marker scan in ASCII only would pass a stale KMD. An experiment package must carry all markers of its feature.
"""
import io
import pathlib
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_diag_absent as d  # noqa: E402


def pkg(**files):
    p = pathlib.Path(tempfile.mkdtemp())
    for name, data in files.items():
        (p / name.replace("_", ".", 1)).write_bytes(data)
    return str(p)


def run(*argv):
    out = io.StringIO()
    with redirect_stdout(out):
        rc = d.main(list(argv))
    return rc, out.getvalue()


class DiagAbsent(unittest.TestCase):
    def test_standing_clean(self):
        rc, o = run(pkg(a_sys=b"\0" * 64 + "Wom1GpuPerfReceipt".encode("utf-16-le"), b_dll=b"measure-d3d12-dispatch"))
        self.assertEqual(rc, 0, o)
        for f in ("c84-ingress", "c84-c2", "k48-replace", "wic-dump", "c4-switch", "b19-conformance"):
            self.assertIn(f"DIAG_ABSENT {f}", o)

    def test_utf16_kmd_switch_fails_the_standing_check(self):
        rc, o = run(pkg(a_sys=b"xx" + "Wom1TaCoreMask".encode("utf-16-le") + b"\0\0"))
        self.assertEqual(rc, 1)
        self.assertIn("DIAG_PRESENT c4-switch markers 1/1 (want ABSENT)", o)
        rc, o = run(pkg(a_sys="Wom1WorkItemDump".encode("utf-16-le")))
        self.assertEqual(rc, 1)
        self.assertIn("DIAG_PRESENT wic-dump", o)

    def test_b19_word_in_the_umd_fails(self):
        rc, o = run(pkg(u_dll=b"..APPLE_AGX_D3D12_CONFORMANCE..measure-d3d12-conformance.."))
        self.assertEqual(rc, 1)
        self.assertIn("DIAG_PRESENT b19-conformance markers 2/2", o)

    def test_c84_diagnostic_package_carries_both_c84_features(self):
        # one define (APPLE_AGX_D3D12_DIAG_INGRESS) builds the receipt run and C2: the kit expects both, the standing
        # check rejects either; the production present receipt name alone is not a C2 marker
        both = b" ".join(d.FEATURES["c84-ingress"] + d.FEATURES["c84-c2"])
        rc, o = run(pkg(u_dll=both), "--expect", "c84-ingress", "--expect", "c84-c2")
        self.assertEqual(rc, 0, o)
        rc, o = run(pkg(u_dll=both))
        self.assertEqual(rc, 1)
        self.assertIn("DIAG_PRESENT c84-c2 markers 9/9 (want ABSENT)", o)
        rc, o = run(pkg(u_dll=b"..measure-d3d12-present\0measure-d3d12-execute.."))
        self.assertEqual(rc, 0, o)

    def test_experiment_expect(self):
        k48 = b" ".join(d.FEATURES["k48-replace"])
        rc, o = run(pkg(u_dll=k48), "--expect", "k48-replace")
        self.assertEqual(rc, 0, o)
        rc, o = run(pkg(u_dll=k48[:40]), "--expect", "k48-replace")
        self.assertEqual(rc, 1)


if __name__ == "__main__":
    unittest.main()
