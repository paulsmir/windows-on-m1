"""tools/audio/sense_harmonics.py: which part makes the harmonics - read from raw SpkSenseRcpt texts (sheet S-HARM)."""
import cmath
import math
import random
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "audio"))
import sense_harmonics as sh  # noqa: E402

TONE = {0: 17.88, 1: 20.98, 2: 18.52, 3: 20.70}  # EXP3318 at -60 dB, LSB peak: L I, L V, R I, R V


def raw(harm=(), tone=TONE, version=4, chunks=1200, noise=0.0077, start=0.7, seed=1, vch=(1, 3)):
    """`reg query` text.  harm: {(channel, harmonic): (LSB peak, phase to the tone in degrees)}; the capture starts anywhere."""
    rnd, harm = random.Random(seed), dict(harm)
    ich = [c for c in range(4) if c not in vch]
    n = [chunks // 2, chunks - chunks // 2]

    def pair(k, amp, phase):  # A cos(w t + phase) in bank k: the cosine and the sine sum, LSB x 256
        z = amp * cmath.exp(1j * phase) + complex(rnd.gauss(0, noise), rnd.gauss(0, noise))
        m = 2400 * 256 / 2 * n[k]
        return struct.pack("<2q", round(z.real * m), round(-z.imag * m))

    def line(k, c, h):
        a, p = harm.get((c, h), (0.0, 0.0))
        return pair(k, a, h * start + math.radians(p))
    b = bytearray(1288)
    size = {3: 2000, 4: 2576}[version]
    struct.pack_into("<12I", b, 0, version, size, 2400, chunks + 2, 0, 1, 0, 1, 0, 2, 0, 0)
    struct.pack_into("<2B", b, 1108, *vch)
    b += struct.pack("<2I", *n)
    b += b"".join(pair(k, tone[c], start) for k in (0, 1) for c in range(4))
    b += b"".join(line(k, c, h) for k in (0, 1) for c in vch for h in range(2, 11))
    if version == 4:
        b += b"".join(line(k, c, h) for k in (0, 1) for c in ich for h in range(2, 11))
    assert len(b) == size
    return "    SpkSenseRcpt    REG_BINARY    " + (bytes(b) + bytes(24)).hex().upper() + "\r\n"


V = {(1, 2): (0.530, 5), (1, 3): (0.240, -24), (1, 4): (0.106, -29)}  # EXP3318, left V


class SenseHarmonicsTests(unittest.TestCase):
    def test_amplitude_and_phase(self):
        for start in (0.0, 0.7, 2.9, -1.3):  # where the capture begins does not matter
            r = sh.read(raw(V, start=start))
            self.assertAlmostEqual(abs(r["tone"][1]), 20.98, delta=0.03)
            for h, (a, p) in {2: (0.530, 5), 3: (0.240, -24), 4: (0.106, -29)}.items():
                got = sh.relative(r, 1, h)
                self.assertAlmostEqual(abs(got), a, delta=0.03)
                self.assertAlmostEqual(math.degrees(cmath.phase(got)), p, delta=12)

    def test_the_amplifier_makes_them(self):
        # the output itself is bent: the current has the same harmonics, by the same load
        i = {(0, h): (a * 17.88 / 20.98, p) for (_, h), (a, p) in V.items()}
        left, right = sh.source(sh.read(raw({**V, **i})))
        self.assertEqual((left["verdict"], right["verdict"]), ("IN THE OUTPUT", "CLEAN"))
        # a load that is higher at 2 kHz lets less current through
        less = {k: (0.7 * a, p) for k, (a, p) in i.items()}
        self.assertEqual(sh.source(sh.read(raw({**V, **less})))[0]["verdict"], "IN THE OUTPUT")

    def test_the_voltage_sense_makes_them(self):
        for seed in range(20):
            self.assertEqual(sh.source(sh.read(raw(V, seed=seed)))[0]["verdict"], "ONLY IN THE V SENSE")

    def test_the_right_side_and_other_channels(self):
        right = {(3, h): x for (_, h), x in V.items()}
        self.assertEqual([x["verdict"] for x in sh.source(sh.read(raw(right)))], ["CLEAN", "ONLY IN THE V SENSE"])
        swapped = {(0, h): x for (_, h), x in V.items()}  # V on 0 and 2: the current is on 1 and 3
        self.assertEqual(sh.source(sh.read(raw(swapped, vch=(0, 2))))[0]["verdict"], "ONLY IN THE V SENSE")

    def test_harmonics_in_the_current_alone(self):
        i = {(0, 2): (0.5, 0)}
        self.assertEqual(sh.source(sh.read(raw(i)))[0]["verdict"], "ONLY IN THE CURRENT")

    def test_no_conclusion_without_the_data_for_it(self):
        self.assertEqual(sh.source(sh.read(raw(V, version=3)))[0]["verdict"], "CURRENT NOT RECORDED")
        half = {(0, 2): (0.35 * 0.530 * 17.88 / 20.98, 5)}
        self.assertEqual(sh.source(sh.read(raw({**V, **half})))[0]["verdict"], "UNCLEAR")
        # so short that the current could hide them
        self.assertEqual(sh.source(sh.read(raw(V, noise=0.11, seed=3)))[0]["verdict"], "UNCLEAR")
        with self.assertRaises(ValueError):
            sh.read(raw(V, chunks=0))

    def test_limit_is_one_percent_and_never_below_the_noise(self):
        self.assertAlmostEqual(sh.limit(20.98, 0.008), 0.2098)
        self.assertAlmostEqual(sh.limit(2.09, 0.008), 0.040)

    def test_law_of_growth(self):
        # three levels: the exponent tells a square (2) from a share of the tone (1) and a fixed size (0)
        def run(db, power):
            k = 10 ** (db / 20)
            return sh.read(raw({(1, 2): (0.53 * k ** power, 5)}, tone={c: a * k for c, a in TONE.items()}, seed=int(-db) + 1))
        for power in (0, 1, 2):
            e, err = sh.growth(run(-10, power), run(0, power), 1, 2)
            self.assertAlmostEqual(e, power, delta=max(3 * err, 0.05))
            self.assertLess(err, 0.3)

    def test_gain_between_two_levels(self):
        lower = sh.read(raw(tone={c: a / 10 for c, a in TONE.items()}, seed=2))
        g, err = sh.gain(lower, sh.read(raw(tone={**TONE, 1: 20.98 * 0.9745})), 1, 20)
        self.assertAlmostEqual(g, -0.0255, delta=4 * err)
        self.assertLess(err, 0.006)


if __name__ == "__main__":
    unittest.main()
