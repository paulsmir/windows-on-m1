"""PWR12 step U2 verdict.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A U2 run called good although Windows never switched the monitor, the
panel was never blanked, the fail-safe had to help, or the log belongs to another step or an older, better run.
"""
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "lid_sleep"))
import display_power_gate as g  # noqa: E402

OFF_ON = [(1, 4), (2, 0), (1, 1), (2, 1)]


def receipt(events=OFF_ON, **values):
    v = dict(Version=2, Bytes=g.SIZE, SourceVisible=1, ChildCalls=2, VisibilityCalls=2)
    v.update(values)
    blob = struct.pack("<26i", *(v.get(n, 0) for n in g.FIELDS))
    for i, (kind, arg) in enumerate(events):
        blob += struct.pack("<6I", i + 1, kind, arg, 0, 0, 1000 * i)
    return blob.ljust(g.SIZE, b"\0").hex().upper()


GOOD = dict(Supported=1, Blanks=1, Ons=1, Stored=1, Pending=1, SwapLatches=1, Renewals=11)


class GateTests(unittest.TestCase):
    def run_gate(self, step, switch, hexa=None, rc=0, before="", end=True):
        text = before + f"t START off_s=60 watch=0\nt display=0\nt switch={switch}\n"
        text += f"t receipt={hexa}\n" if hexa else ""
        text += f"t END rc={rc} went_off=True back_ms=900\n" if end else ""
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "log.txt"
            path.write_text(text)
            return g.main([str(path), "--step", step])

    def test_good_runs(self):
        self.assertEqual(self.run_gate("off", "absent"), 0)
        self.assertEqual(self.run_gate("observe", "1", receipt()), 0)
        self.assertEqual(self.run_gate("cycle", "1", receipt(**GOOD)), 0)
        self.assertEqual(self.run_gate("lease", "2", receipt(**{**GOOD, "Renewals": 0})), 0)

    def test_bad_runs(self):
        for step, switch, hexa in (
                ("off", "1", None),
                ("observe", "1", None),
                ("observe", "1", receipt(events=[(2, 0), (2, 1)])),
                ("observe", "1", receipt(events=[(1, 4)])),
                ("observe", "1", receipt(**GOOD)),
                ("cycle", "1", receipt()),
                ("cycle", "2", receipt(**GOOD)),
                ("cycle", "1", receipt(**{**GOOD, "Renewals": 2})),
                ("cycle", "1", receipt(**{**GOOD, "SwapLatches": 0})),
                ("cycle", "1", receipt(**{**GOOD, "State": 2})),
                ("lease", "2", receipt(**GOOD))):
            self.assertEqual(self.run_gate(step, switch, hexa), 1, (step, switch))
        for name in ("Failed", "SwapFailures", "SwapTimeouts", "ForcedOns", "RenewFailures", "Unexpected",
                     "LeasesLost", "ChildIgnored"):
            self.assertEqual(self.run_gate("cycle", "1", receipt(**{**GOOD, name: 1})), 1, name)
        self.assertEqual(self.run_gate("cycle", "1", receipt(**GOOD), rc=3), 1)

    def test_only_the_last_complete_run_counts(self):
        good = f"t START off_s=60 watch=0\nt switch=1\nt receipt={receipt(**GOOD)}\nt END rc=0 went_off=True\n"
        self.assertEqual(self.run_gate("cycle", "1", receipt(), before=good), 1)
        self.assertEqual(self.run_gate("cycle", "1", before=good), 1)
        self.assertEqual(self.run_gate("cycle", "1", receipt(**GOOD), before=good, end=False), 2)
        self.assertEqual(self.run_gate("cycle", "1", receipt(**GOOD)[:-8]), 2)


if __name__ == "__main__":
    unittest.main()
