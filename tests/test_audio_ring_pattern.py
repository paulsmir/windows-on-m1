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


def raw(pattern, seed=1, chunks=1202, elapsed=None, gap=50040, starts=1, capture=1, laps=562, noise=8.0, cut=0, band=None, amp=0.15, frames=F, version=3):
    """The text of `reg query` for a capture whose V words repeat `pattern` (left, right) under white noise."""
    rnd = random.Random(seed)
    size = {3: 2000, 4: 2576}[version]
    sense = [version, size, 2400, chunks, 0, starts, 0, 1, 0, 2, (chunks - 1) * 50000 - 160 if elapsed is None else elapsed, gap]
    ring = struct.pack("<8I2BHI", 1, 51240, capture, frames, 2400, chunks, chunks - 2, 0, 1, 3, 0, 0)
    ring += struct.pack("<%dH" % (2 * F), *([laps] * frames + [0] * (F - frames)) * 2)
    for _ in range(2):
        for v in range(2):
            # `band`: narrow-band noise (EXP3312, right side): another amplitude and phase in each bank
            lines = [(k, rnd.gauss(0, amp / 1.4), rnd.gauss(0, amp / 1.4)) for k in (band or ())]
            wave = [sum(c * math.cos(math.tau * k * i / F) + d * math.sin(math.tau * k * i / F) for k, c, d in lines) for i in range(F)]
            ring += struct.pack("<%di" % F, *[round(laps * (pattern[v][i] + wave[i]) + rnd.gauss(0, noise * math.sqrt(laps))) for i in range(frames)] + [0] * (F - frames))
    ring += bytes(24)
    text = "    SpkSenseRcpt    REG_BINARY    " + (struct.pack("<12I", *sense) + bytes(size - 24)).hex().upper() + "\r\n"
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

    def test_the_next_sense_receipt_is_read_too(self):
        # 0.1.12.30: SpkSenseRcpt v4 is v3 with 576 bytes more behind it
        self.assertEqual(rp.problems(rp.read(raw(ZERO, version=4))), [])
        with self.assertRaises(ValueError):  # the size of one version under the number of the other
            rp.read(raw(ZERO, version=4).replace("REG_BINARY    04", "REG_BINARY    03", 1))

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

    def test_narrow_band_noise_is_no_repeat(self):
        # EXP3312, muted: the right V sense has noise at 8.68..8.83 kHz.  It is not the same in both banks, so nothing
        # repeats, but its power is far above a limit made for white noise.
        for seed in range(8):
            for side in rp.folds(rp.read(raw(ZERO, seed, band=range(463, 472)))):
                self.assertFalse(side["repeats"], (seed, side))
                self.assertFalse(side["unclear"])
                self.assertTrue(any(lo <= 8700 and hi >= 8800 for lo, hi in side["unstable"]), side["unstable"])

    def test_repeat_is_found_beside_narrow_band_noise(self):
        for period in (2560, 256, 16):
            for seed in range(4):
                for side in rp.folds(rp.read(raw(block(3, 0.5, period), seed, band=range(463, 472)))):
                    self.assertEqual((side["repeats"], side["period"]), (True, period))
        b = block(5)
        r = rp.compare(rp.read(raw(b, 1, band=range(463, 472))), rp.read(raw(turn(b, 777), 2, band=range(74, 79))))
        self.assertEqual((r["verdict"], r["shift"]), ("SAME", 777))

    def test_weak_blocks_of_a_muted_run_are_told_apart(self):
        # strength and noise of the right side in EXP3312 (-100 dB): two silent runs are enough
        for seed in range(5):
            b = block(1000 + seed, 0.112)
            x = rp.read(raw(b, seed, noise=6.7))
            r = rp.compare(x, rp.read(raw(turn(b, 37 * seed + 5), 100 + seed, noise=6.7)))
            self.assertEqual((r["verdict"], r["shift"]), ("SAME", 37 * seed + 5))
            self.assertEqual(rp.compare(x, rp.read(raw(block(5000 + seed, 0.112), 200 + seed, noise=6.7)))["verdict"], "DIFFERENT")

    def test_a_frozen_ring_is_told_from_foreign_data(self):
        # an old state of our own ring played in a loop: 1 kHz is 53.33 periods of 2560 frames, so its power sits beside
        # 1000 Hz, wherever the snapshot wraps and also when it mixes the tone of a few laps
        def tone(cuts):
            return [[0.209 * math.sin(math.tau * i / 48 + 2.1 * sum(i >= c for c in cuts)) for i in range(F)]] * 2
        for seed, cuts in enumerate(((), (700,), (300, 1500), (200, 900, 1700, 2300))):
            for side in rp.folds(rp.read(raw(turn(tone(cuts), 311 * seed), seed, noise=6.7, band=range(463, 472)))):
                self.assertTrue(side["repeats"])
                self.assertGreater(side["near_tone"], 0.7)
                self.assertEqual(side["kind"], "FROZEN TONE")
        for seed in range(4):
            for side in rp.folds(rp.read(raw(block(70 + seed, 0.112), seed, noise=6.7))):
                if side["repeats"]:
                    self.assertLess(side["near_tone"], 0.1)
                    self.assertEqual(side["kind"], "NOT THE TONE")

    def test_two_packets_at_two_device_addresses(self):
        # an event-driven stream (sheet S-RING, A3): 2 x 480 frames, each packet at its own device address.  Which half
        # of the ring carries the tone, and is the other one the known block?
        foreign = block(77, 0.112)
        ref = rp.read(raw(foreign, 5, noise=6.7))
        for seed in range(4):
            start = 137 * seed  # the capture starts anywhere in the ring

            def ring(first, second):
                out = []
                for v in (0, 1):
                    x = [first(v, i) for i in range(480)] + [second(v, i) for i in range(480)]
                    out.append(x[start:] + x[:start] + [0.0] * (F - 960))
                return rp.read(raw(out, 20 + seed, noise=6.7, laps=1500, frames=960))

            def tone(v, i):
                return 0.209 * math.sin(math.tau * i / 48)

            def alien(v, i):
                return foreign[v][(600 + i) % F]
            one, both, none = ring(alien, tone), ring(tone, tone), ring(alien, lambda v, i: foreign[v][(1800 + i) % F])
            for x in (one, both, none):
                self.assertEqual(rp.problems(x), [])
            h = rp.halves(one, ref)
            self.assertEqual(h["verdict"], "TONE IN ONE HALF")
            for x in h["sides"]:  # the cut between the packets is found to some frames only
                self.assertAlmostEqual(x["block_at"], 600, delta=5)
            self.assertLess(min(abs(h["cut"] - c) for c in ((480 - start) % 480, (480 - start) % 480 + 480)), 40)
            self.assertEqual(rp.halves(both, ref)["verdict"], "TONE IN BOTH HALVES")
            self.assertEqual(rp.halves(none, ref)["verdict"], "NO TONE")

    def test_white_noise_alone_never_repeats(self):
        for seed in range(40):
            for side in rp.folds(rp.read(raw(ZERO, 100 + seed))):
                self.assertFalse(side["repeats"], (seed, side))

    def test_a_pattern_unstable_everywhere_is_unclear(self):
        # not "nothing repeats": a block that changes during the run must not be hidden
        for side in rp.folds(rp.read(raw(ZERO, 9, band=range(100, 1200, 7), amp=0.3))):
            self.assertTrue(side["unclear"])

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
