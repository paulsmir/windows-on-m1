"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The C84 wait census must tell an egress wait on the owner's own render fence (a GPU signal from the owner context
already queued: QUEUED_GPU, never gated) from a wait on a fence another process signals from the CPU (FUTURE), and
must count owner work the GPU started before a FUTURE wait was released (EARLY) with its summed time. A wrong column
mapping of the tracerpt payload (fence/value/packet) or picking a non-owner context would misclassify the waits.
"""
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_dxg_wait_census as c  # noqa: E402

OWN, Q, OWNF, PF = "0xO1", "0xQ1", "0xF0", "0xF1"


def ev(eid, t, pid, *data):
    head = ["Microsoft-Windows-DxgKrnl", "Info", str(eid), "0", "17", "0", "0", "0", "0x0", f"0x{pid:08X}", "0x1", "0",
            "", "", "{0}", "", str(t), "0", "0"]
    return ", ".join(head + [str(d) for d in data]) + "\n"


def trace(early):
    lines = ["Event Name, Type, Event ID\n"]
    t = 1_000_000
    for k in range(4):
        base = t + k * 200_000
        lines.append(ev(178, base, 0x10, OWN, "DXGKETW_RENDER_COMMAND_BUFFER", 100 + 2 * k, 0))
        lines.append(ev(294, base + 10, 0x10, 1, OWN, 0, 1, OWNF, 10 + k, "0x1"))
        lines.append(ev(244, base + 20, 0x10, Q, k, 4, OWNF, 10 + k, f"0xA{k}", "0xD"))      # egress wait
        lines.append(ev(244, base + 30, 0x10, Q, k, 4, PF, 5 + k, f"0xB{k}", "0xD"))          # present wait
        lines.append(ev(178, base + 40, 0x10, OWN, "DXGKETW_RENDER_COMMAND_BUFFER", 101 + 2 * k, 0))
        rel = base + 1000
        start = rel - 300 if (early and k % 2 == 0) else rel + 300
        lines.append(ev(175, start, 4, OWN, "0x0", "DXGKETW_CLIENT_RENDER_BUFFER", k, 101 + 2 * k))
        lines.append(ev(551, rel, 0x540, 1, PF, "0xD", 5 + k, "false"))
        lines.append(ev(238, rel + 1, 0x540, f"0xB{k}", Q))
        lines.append(ev(552, base + 2000, 4, 1, OWNF, "0xD", 10 + k, "false"))
        lines.append(ev(238, base + 2001, 4, f"0xA{k}", Q))
    d = pathlib.Path(tempfile.mkdtemp())
    (d / "t.csv").write_text("".join(lines))
    return str(d / "t.csv")


class Census(unittest.TestCase):
    def run_c(self, early):
        out = io.StringIO()
        return c.census(c.load(trace(early)), out), out.getvalue()

    def test_classes(self):
        r, o = self.run_c(False)
        self.assertIn(f"DXGW owner {OWN} waits 8", o)
        self.assertEqual(r[OWNF]["states"], {"QUEUED_GPU": 4})
        self.assertEqual(r[OWNF]["signer"], "gpu:owner")
        self.assertEqual(r[PF]["states"], {"FUTURE": 4})
        self.assertEqual(r[PF]["signer"], "cpu:pid0x540")
        self.assertIn(f"DXGW_EARLY fence {PF} frames 4 early 0", o)

    def test_early(self):
        r, o = self.run_c(True)
        self.assertIn(f"DXGW_EARLY fence {PF} frames 4 early 2 early_us [30, 30, 30, 30, 30] sum_us 60", o)


if __name__ == "__main__":
    unittest.main()
