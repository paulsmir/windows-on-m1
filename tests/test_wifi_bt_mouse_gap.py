"""Host test of the Bluetooth classifier in tools/wifi_bt/mouse_gap.cs (EXP2738: the
HID-over-GATT mouse was counted as "other").  The C# rule and its self-test table are read
from the source and applied here; the same table runs in the compiled tool with --selftest
(on the builder / guest, where csc exists)."""
import re
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / "tools/wifi_bt/mouse_gap.cs"


def marks(src):
    body = re.search(r"BluetoothMarks = \{(.*?)\};", src, re.S).group(1)
    return re.findall(r'"([^"]+)"', body)


def cases(src):
    body = re.search(r"SelfTestCases = \{(.*?)\};", src, re.S).group(1)
    return [(p, e == "1") for p, e in re.findall(r'\{ @"([^"]+)", "([01])" \}', body)]


def is_bt(path, ms):
    u = path.upper()
    return any(m in u for m in ms)


class MouseGapClassifier(unittest.TestCase):
    def setUp(self):
        self.src = SRC.read_text()

    def test_marks_are_exact(self):
        self.assertEqual(marks(self.src), ["BTH", "{00001812-0000-1000-8000-00805F9B34FB}",
                                           "{00001124-0000-1000-8000-00805F9B34FB}"])

    def test_selftest_table(self):
        cs = cases(self.src)
        self.assertGreaterEqual(len(cs), 8)
        self.assertTrue(any(e for _, e in cs) and any(not e for _, e in cs))
        for p, e in cs:
            self.assertEqual(is_bt(p, marks(self.src)), e, p)

    def test_hogp_mouse_was_missed_by_the_old_rule(self):
        hogp = [p for p, e in cases(self.src) if e and p.upper().startswith("\\\\?\\HID#{00001812")]
        self.assertEqual(len(hogp), 1)
        self.assertFalse(is_bt(hogp[0], ["BTH"]))           # EXP2738: "other"
        self.assertTrue(is_bt(hogp[0], marks(self.src)))

    def test_classifier_is_used_and_selftest_wired(self):
        self.assertIn("IsBluetoothPath(sb.ToString())", self.src)
        self.assertIn('args[0] == "--selftest"', self.src)
        self.assertNotIn('Contains("BTH");', self.src)      # the old single test is gone


if __name__ == "__main__":
    unittest.main()
