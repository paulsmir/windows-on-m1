"""smc_receipt_decode.lid_gate (PWR12): the lid counters between two telemetry reads."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import smc_receipt_decode as dec  # noqa: E402


def tel(**kw):
    t = dict(BootId=7, StartCount=3, ButtonsEnabled=1, LidPresent=1, LidClosed=0, ButtonPolls=1000,
             ButtonReadErrors=0, LidChanges=0, LidReported=1, Errors=0, IdMismatch=0, RtkFault=0)
    t.update(kw)
    return t


class LidGate(unittest.TestCase):
    def fails(self, b, a, mode="lid", n=2):
        return dec.lid_gate(b, a, mode, n)[0]

    def test_close_and_open_taken_by_windows(self):
        self.assertEqual(self.fails(tel(), tel(ButtonPolls=2200, LidChanges=2, LidReported=3)), [])

    def test_windows_did_not_take_the_moves(self):
        f = self.fails(tel(), tel(ButtonPolls=2200, LidChanges=2, LidReported=1))
        self.assertEqual(f, ["LidReported +2 (Windows took every move)"])

    def test_windows_never_connected(self):
        f = self.fails(tel(LidReported=0), tel(ButtonPolls=2200, LidChanges=2, LidReported=0))
        self.assertIn("first state taken by Windows", f)

    def test_observe(self):
        b, a = tel(ButtonsEnabled=4, LidReported=0), tel(ButtonsEnabled=4, LidReported=0, ButtonPolls=2200)
        self.assertEqual(self.fails(b, a, "observe", 0), [])
        self.assertIn("LidChanges +0", self.fails(b, dict(a, LidChanges=1), "observe", 0))  # a phantom move
        self.assertTrue(self.fails(b, dict(a, LidReported=1), "observe", 0))

    def test_wrong_state_or_dead_poll(self):
        a = tel(ButtonPolls=2200, LidChanges=2, LidReported=3)
        for bad in (dict(LidClosed=1), dict(LidPresent=0), dict(ButtonPolls=1000), dict(BootId=8),
                    dict(StartCount=4), dict(ButtonReadErrors=50), dict(ButtonsEnabled=0), dict(RtkFault=1)):
            self.assertTrue(self.fails(tel(), dict(a, **bad)), bad)


if __name__ == "__main__":
    unittest.main()
