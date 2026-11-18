"""Camera indicator observer reader (tools/camera-led/led_read.py): the
contract of docs/drivers/webcam/LED-OBSERVER-CARD.md parts 2-4.

Every frame here is synthetic and generated inside the test (a dark bezel
with fixed texture, a lens dot, an optional green LED dot, a wall region);
no real bench image is read or stored."""
from pathlib import Path
import importlib.util
import json
import os
import random
import tempfile
import unittest

try:
    from PIL import Image
except ImportError:  # pragma: no cover
    Image = None

ROOT = Path(__file__).resolve().parents[1]
READER = ROOT / "tools/camera-led/led_read.py"

W, H = 240, 180
REGIONS = {"lid-led": [0.25, 0.20, 0.75, 0.80], "led-ambient": [0.0, 0.0, 0.2, 0.2]}
LED = (150, 90)    # frame pixels, inside lid-led
LENS = (126, 92)
BASE_EV_ISO, BASE_EXPOSURE_NS = 400, 40_000_000


def load_reader():
    spec = importlib.util.spec_from_file_location("led_read", READER)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def scene(lit, shift=0, wall=150, seed=0):
    """RGB bytes of one frame.  The bezel texture is fixed (seed 1234); only
    the sensor noise depends on `seed`."""
    tex = random.Random(1234)
    blocks = [[tex.randint(-10, 10) for _ in range(W // 4 + 4)] for _ in range(H // 4 + 4)]
    noise = random.Random(seed)
    out = bytearray(W * H * 3)
    for y in range(H):
        for x in range(W):
            sx = x - shift
            if x < W * 0.2 and y < H * 0.2:
                r = g = b = wall
            elif y < 40:
                r = g = b = 120 + blocks[y // 4][max(sx, 0) // 4] // 2   # wall above the lid
            else:
                v = 22 + blocks[y // 4][max(sx, 0) // 4]
                if (sx - LENS[0]) ** 2 + (y - LENS[1]) ** 2 <= 16:
                    v = 70
                r = g = b = v
                if lit and (sx - LED[0]) ** 2 + (y - LED[1]) ** 2 <= 4:
                    r, g, b = 40, 210, 40
            n = noise.randint(-2, 2)
            i = (y * W + x) * 3
            out[i] = max(0, min(255, r + n))
            out[i + 1] = max(0, min(255, g + n))
            out[i + 2] = max(0, min(255, b + n))
    return bytes(out)


class LedReaderContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if Image is None:
            raise unittest.SkipTest("Pillow not installed")
        cls.reader = load_reader()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.home = Path(self.tmp.name)
        (self.home / "regions.json").write_text(json.dumps(REGIONS))
        self.old_home = os.environ.get("BENCH_CAM_HOME")
        os.environ["BENCH_CAM_HOME"] = str(self.home)
        self.n = 0

    def tearDown(self):
        if self.old_home is None:
            os.environ.pop("BENCH_CAM_HOME", None)
        else:
            os.environ["BENCH_CAM_HOME"] = self.old_home
        self.tmp.cleanup()

    def frame(self, lit, t, shift=0, wall=150, ev=0.0, settled=True):
        self.n += 1
        stem = f"F{self.n:04d}"
        Image.frombytes("RGB", (W, H), scene(lit, shift, wall, seed=self.n)).save(self.home / f"{stem}.png")
        side = {
            "taken_utc": t,
            "phone": {"iso": BASE_EV_ISO, "exposure_ns": int(BASE_EXPOSURE_NS * (2 ** ev)), "settled": settled},
        }
        (self.home / f"{stem}.json").write_text(json.dumps(side))
        return self.home / f"{stem}.png"

    def stamp(self, s):
        return f"2026-11-18T10:{s // 60:02d}:{s % 60:02d}Z"

    def control(self):
        lit = [self.frame(True, self.stamp(i)) for i in range(20)]
        dark = [self.frame(False, self.stamp(30 + i)) for i in range(20)]
        result = self.reader.calibrate("LEDCTL-T", lit, dark)
        self.assertTrue(result["passed"], result)
        return result

    # --- verdict set and calibration -------------------------------------
    def test_verdict_set_is_the_cards(self):
        self.assertEqual(set(self.reader.VERDICTS), {"lit", "dark", "indeterminate", "invalid"})
        self.assertEqual(set(self.reader.OBSERVATIONS), {"lit", "dark"})

    def test_control_passes_and_writes_only_its_json(self):
        before = set(os.listdir(self.home))
        r = self.control()
        self.assertEqual((r["lit_frames"], r["dark_frames"]), (20, 20))
        self.assertGreaterEqual(r["lit_min"], 2 * r["dark_max"])
        self.assertGreaterEqual(r["lit_min"] - r["dark_max"], 6)
        written = {n for n in set(os.listdir(self.home)) - before if not n.startswith("F")}  # F* = test frames
        self.assertEqual(written, {"led-control-LEDCTL-T.json"})

    def test_control_with_overlapping_scores_is_rejected(self):
        lit = [self.frame(False, self.stamp(i)) for i in range(20)]  # "lit" frames that are dark
        dark = [self.frame(False, self.stamp(30 + i)) for i in range(20)]
        r = self.reader.calibrate("LEDCTL-BAD", lit, dark)
        self.assertFalse(r["passed"])
        with self.assertRaises(self.reader.ReaderError):
            self.reader.classify("LEDCTL-BAD", self.stamp(100), self.stamp(110), [])

    def test_unsettled_control_frames_are_excluded_not_counted(self):
        lit = [self.frame(True, self.stamp(i), settled=i >= 2) for i in range(22)]
        dark = [self.frame(False, self.stamp(30 + i)) for i in range(20)]
        r = self.reader.calibrate("LEDCTL-U", lit, dark)
        self.assertTrue(r["passed"], r)
        self.assertEqual((r["lit_frames"], r["lit_unsettled"]), (20, 2))
        lit = [self.frame(True, self.stamp(60 + i), settled=i >= 3) for i in range(22)]
        self.assertFalse(self.reader.calibrate("LEDCTL-U2", lit, dark)["passed"])  # 19 valid

    def test_control_needs_twenty_frames_each(self):
        lit = [self.frame(True, self.stamp(i)) for i in range(19)]
        dark = [self.frame(False, self.stamp(30 + i)) for i in range(20)]
        self.assertFalse(self.reader.calibrate("LEDCTL-FEW", lit, dark)["passed"])

    # --- one frame per verdict and per invalid reason ----------------------
    def verdict(self, path):
        return self.reader.classify_frame(self.reader.load_control("LEDCTL-T"), path)

    def test_synthetic_lit_and_dark(self):
        self.control()
        lit = self.verdict(self.frame(True, self.stamp(200)))
        dark = self.verdict(self.frame(False, self.stamp(205)))
        self.assertEqual(lit["verdict"], "lit", lit)
        self.assertEqual(dark["verdict"], "dark", dark)

    def test_registration_lost_is_invalid(self):
        self.control()
        v = self.verdict(self.frame(False, self.stamp(200), shift=10))
        self.assertEqual(v["verdict"], "invalid")
        self.assertIn("registration", v["reasons"])

    def test_exposure_outside_one_ev_is_invalid(self):
        self.control()
        v = self.verdict(self.frame(False, self.stamp(200), ev=2.0))
        self.assertEqual(v["verdict"], "invalid")
        self.assertIn("exposure", v["reasons"])
        ok = self.verdict(self.frame(False, self.stamp(205), ev=0.9))
        self.assertNotIn("exposure", ok["reasons"])

    def test_ambient_outside_25_percent_is_invalid(self):
        self.control()
        v = self.verdict(self.frame(False, self.stamp(200), wall=230))  # +53 %
        self.assertEqual(v["verdict"], "invalid")
        self.assertIn("ambient", v["reasons"])
        ok = self.verdict(self.frame(False, self.stamp(205), wall=170))  # +13 %
        self.assertNotIn("ambient", ok["reasons"])

    def test_unsettled_capture_is_invalid(self):
        self.control()
        v = self.verdict(self.frame(False, self.stamp(200), settled=False))
        self.assertEqual(v["verdict"], "invalid")
        self.assertIn("capture", v["reasons"])

    def test_indeterminate_score(self):
        ctl = self.control()
        f = self.reader.frame_verdict(ctl, score=(ctl["threshold"] + ctl["dark_limit"]) / 2, reasons=[])
        self.assertEqual(f, "indeterminate")
        self.assertEqual(self.reader.frame_verdict(ctl, score=ctl["threshold"], reasons=[]), "lit")
        self.assertEqual(self.reader.frame_verdict(ctl, score=ctl["threshold"] + 50, reasons=["ambient"]), "invalid")

    # --- run windows --------------------------------------------------------
    def run_window(self, frames, start=110, end=140):
        return self.reader.classify("LEDCTL-T", self.stamp(start), self.stamp(end), frames)

    def test_observed_dark(self):
        self.control()
        frames = [self.frame(False, self.stamp(s)) for s in range(100, 152, 5)]
        r = self.run_window(frames)
        self.assertEqual(r["verdict"], "observed dark", r)
        self.assertEqual(r["counts"]["dark"], len(frames))
        self.assertNotIn(".png", json.dumps(r))  # no frame path leaves the reader

    def test_one_lit_among_dark_is_observed_lit(self):
        self.control()
        frames = [self.frame(s == 120, self.stamp(s)) for s in range(100, 152, 5)]
        r = self.run_window(frames)
        self.assertEqual(r["verdict"], "observed lit")
        self.assertEqual(r["lit_utc"], [self.stamp(120)])

    def test_lit_frame_kept_even_when_others_invalid(self):
        self.control()
        frames = [self.frame(s == 120, self.stamp(s), shift=10 if s == 130 else 0) for s in range(100, 152, 5)]
        r = self.run_window(frames)
        self.assertEqual(r["verdict"], "observed lit")
        self.assertEqual(r["counts"]["invalid"], 1)

    def test_gap_over_six_seconds_is_observer_invalid(self):
        self.control()
        frames = [self.frame(False, self.stamp(s)) for s in list(range(100, 121, 5)) + list(range(128, 152, 5))]
        r = self.run_window(frames)
        self.assertEqual(r["verdict"], "observer invalid")
        self.assertTrue(any("gap" in x for x in r["reasons"]), r)

    def test_invalid_frame_makes_run_not_observed(self):
        self.control()
        frames = [self.frame(False, self.stamp(s), ev=2.0 if s == 125 else 0.0) for s in range(100, 152, 5)]
        r = self.run_window(frames)
        self.assertEqual(r["verdict"], "observer invalid")
        self.assertTrue(any("exposure" in x for x in r["reasons"]), r)

    def test_window_not_covered_is_observer_invalid(self):
        self.control()
        frames = [self.frame(False, self.stamp(s)) for s in range(110, 152, 5)]  # starts at start, not start-10
        r = self.run_window(frames)
        self.assertEqual(r["verdict"], "observer invalid")

    # --- data stays local ----------------------------------------------------
    def test_frames_outside_home_are_refused(self):
        self.control()
        with tempfile.TemporaryDirectory() as other:
            p = Path(other) / "x.png"
            Image.frombytes("RGB", (W, H), scene(False)).save(p)
            with self.assertRaises(self.reader.ReaderError):
                self.reader.classify("LEDCTL-T", self.stamp(110), self.stamp(140), [p])

    def test_reader_never_writes_an_image(self):
        src = READER.read_text()
        self.assertNotIn(".save(", src)
        for opt in ("--out", "--output", "--write", "--save", "--dir"):
            self.assertNotIn(opt, src)


if __name__ == "__main__":
    unittest.main()
