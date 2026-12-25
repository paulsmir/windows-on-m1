"""audio_tone.ps1: a left-only and a right-only tone at the same -20 dBFS; the default stays both sides."""
import re
import unittest
from pathlib import Path

SRC = (Path(__file__).resolve().parents[1] / "tools/audio/audio_tone.ps1").read_text()


class ToneSide(unittest.TestCase):
    def test_side_is_validated_and_defaults_to_both(self):
        self.assertRegex(SRC, r"\[ValidateSet\('both', 'left', 'right'\)\]\[string\]\$Side = 'both'")

    def test_level_is_unchanged(self):
        self.assertIn("$amp = [int](32767 * 0.1)", SRC)
        self.assertEqual(len(re.findall(r"\$amp\b", SRC)), 2)

    def test_first_sample_is_left_second_is_right_silent_side_is_zero(self):
        self.assertIn("$l = if ($Side -eq 'right') { [int16]0 } else { $s }", SRC)
        self.assertIn("$r = if ($Side -eq 'left') { [int16]0 } else { $s }", SRC)
        self.assertIn("$bw.Write($l); $bw.Write($r)", SRC)


if __name__ == "__main__":
    unittest.main()
