"""tools/audio/ring_pattern.py: SpkRingRcpt read offline from raw receipts (sheet S-RING)."""
import math
import random
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "audio"))
import ring_pattern as rp  # noqa: E402

F = 2560


def raw(pattern, seed=1, chunks=1202, elapsed=None, gap=50040, starts=1, capture=1, laps=562, noise=8.0, cut=0):
    """The text of `reg query` for a capture whose V words repeat `pattern` (left, right) under white noise."""
    rnd = random.Random(seed)
    sense = [3, 2000, 2400, chunks, 0, starts, 0, 1, 0, 2, (chunks - 1) * 50000 - 160 if elapsed is None else elapsed, gap]
    ring = struct.pack("<8I2BHI", 1, 51240, capture, F, 2400, chunks, chunks - 2, 0, 1, 3, 0, 0)
    ring += struct.pack("<%dH" % (2 * F), *[laps] * (2 * F))
    for _ in range(2):
        for v in range(2):
            ring += struct.pack("<%di" % F, *[round(laps * pattern[v][i] + rnd.gauss(0, noise * math.sqrt(laps))) for i in range(F)])
    ring += bytes(24)
    text = "    SpkSenseRcpt    REG_BINARY    " + (struct.pack("<12I", *sense) + bytes(1976)).hex().upper() + "\r\n"
    return text + "    SpkRingRcpt    REG_BINARY    " + ring.hex().upper()[:len(ring) * 2 - cut] + "\r\n"


def block(seed, rms=1.2, period=F):
    rnd = random.Random(seed)
    b = [[rnd.gauss(0, rms) for _ in range(period)] for _ in range(2)]
    return [[s[i % period] for i in range(F)] for s in b]


def turn(p, k):
    return [s[k:] + s[:k] for s in p]


ZERO = [[0.0] * F] * 2


class RingPatternTests(unittest.TestCase):
    def test_valid_run(self):
        # EXP3308: 1202 chunks took 60049842 us = 1201 x 50 ms - 0.16 ms (elapsed: first to last completion)
        self.assertEqual(rp.problems(rp.read(raw(ZERO))), [])
        for kw, word in ((dict(elapsed=1200 * 50000 - 160), "elapsed"),   # one chunk too few in the time: a double count
                         (dict(elapsed=1202 * 50000), "elapsed"),         # one chunk lost
                         (dict(elapsed=1201 * 50000 + 22580), "elapsed"),  # the clock stood still (checkpoint 3)
                         (dict(gap=75000), "gap"), (dict(starts=2), "capture"), (dict(chunks=900), "50 s")):
            self.assertTrue(any(word in p for p in rp.problems(rp.read(raw(ZERO, **kw)))), kw)

    def test_cut_receipt_is_refused(self):
        with self.assertRaises(ValueError):
            rp.read(raw(ZERO, cut=2))
        with self.assertRaises(ValueError):
            rp.read("SpkSenseRcpt    REG_BINARY    0300")

    def test_shortest_period(self):
        for period in (2560, 1280, 512, 256, 16):
            for side in rp.folds(rp.read(raw(block(3, period=period)))):
                self.assertTrue(side["repeats"])
                self.assertEqual(side["period"], period)
                b = block(3, period=period)[side["v"]]  # a constant offset is no pattern: the tool removes it
                self.assertAlmostEqual(side["rms"], math.sqrt(sum(x * x for x in b) / F - (sum(b) / F) ** 2), delta=0.1)
        for side in rp.folds(rp.read(raw(ZERO))):
            self.assertFalse(side["repeats"])

    def test_same_block_found_at_any_shift(self):
        b = block(5)
        r = rp.compare(rp.read(raw(b, 1)), rp.read(raw(turn(b, 777), 2)))
        self.assertEqual((r["verdict"], r["shift"]), ("SAME", 777))
        self.assertEqual(rp.compare(rp.read(raw(b, 1)), rp.read(raw(block(6), 2)))["verdict"], "DIFFERENT")
        self.assertEqual(rp.compare(rp.read(raw(b, 1)), rp.read(raw(ZERO, 2)))["verdict"], "NOT COMPARABLE")

    def test_one_side_the_same_is_not_the_same(self):
        b, c = block(5), block(6)
        r = rp.compare(rp.read(raw(b, 1)), rp.read(raw([b[0], c[1]], 2)))
        self.assertEqual(r["verdict"], "UNCLEAR")


if __name__ == "__main__":
    unittest.main()
