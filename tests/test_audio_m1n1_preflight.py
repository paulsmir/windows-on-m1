"""Preflight of the m1n1 images for audio boots (EXP3301: both speaker images were built without
APPLE_AUDIO_AMP_BUS=1 and nobody saw it before the boot).  Synthetic images and logs only."""
import importlib.util
import pathlib
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "audio_m1n1_preflight.py"

STANDING = [b"HV: DEEPWFI v1 %s\n", b"HV: SOCPS init %s\n", b"HV: IRQ STORM %u\n"]
PLATFORM = [b"HV: audio platform flags=%u actions=%u failed_mask=0x%x\n"]
AMP = [b"HV: audio amp bus %s (failure=%u i2c1=0x%lx+0x%lx amp=%u:0x%x children=%u)\n", b"/arm-io/i2c1"]
FILTER = [b"HV: APGPIO filter installed mode=%s base 0x%lx\n"]
PAGE = [b"HV: audio SDZ guard page %s at 0x%lx..0x%lx (layout %u, %s) amp_getter=%u ret=%d\n"]
WDT = [b"HV: audio SDZ guard soc-wdt %s ms=%u\n"]

GUARD = STANDING + PLATFORM + AMP + FILTER + PAGE + [b"deny", b"guard"]
RELEASE = STANDING + PLATFORM + AMP + FILTER + PAGE + [b"deny", b"release"]
HEADSET = STANDING + PLATFORM

LOG = (
    "TTY> HV: audio amp bus planned (failure=0 i2c1=0x235014000+0x4000 amp=1:0x31 children=1)\n"
    "TTY> HV: audio platform flags=7 actions=11 failed_mask=0x0 skipped_mask=0x0 refused=0 "
    "SDZ(pin 181) word 0x00076a02->0x00076a02\n"
    "TTY> HV: audio SDZ guard page mapped at 0x300020000..0x300021000 (layout 5, guard) platform=1 armed=1 "
    "cadence=1 cpus=8 sdz_word=0x23c1002d4 tx_serdes=0x238404300 amp_getter=1 ret=0\n"
    "TTY> HV: APGPIO filter installed mode=deny base 0x23c100000 size 0x100000 pins 212 guest pin 195 (map_hook=0)\n"
)


def image(strings):
    return b"\xcf\xfa\xed\xfe\x00" + b"\x00".join(strings) + b"\x00\x01\x02"


def without(strings, part):
    return [s for s in strings if part not in s]


class AudioM1n1Preflight(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location("audio_m1n1_preflight", TOOL)
        cls.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.tool)

    def img(self, strings, level, standing=STANDING):
        return self.tool.check_image(image(strings), level, image(standing) if standing else None)

    def test_good_images_pass(self):
        self.assertEqual(self.img(GUARD, "guard"), [])
        self.assertEqual(self.img(RELEASE, "release"), [])
        self.assertEqual(self.img(HEADSET, "headset"), [])

    def test_missing_amp_bus_is_refused(self):
        for strings, level in ((GUARD, "guard"), (RELEASE, "release")):
            bad = without(without(strings, b"amp bus"), b"i2c1")
            self.assertTrue(any("APPLE_AUDIO_AMP_BUS" in p for p in self.img(bad, level)))

    def test_each_part_is_needed(self):
        for part in (b"platform flags", b"amp bus", b"/arm-io/i2c1", b"filter installed", b"guard page", b"deny",
                     b"DEEPWFI", b"SOCPS", b"IRQ STORM"):
            self.assertNotEqual(self.img(without(GUARD, part), "guard"), [], part)

    def test_wrong_level_is_refused(self):
        self.assertNotEqual(self.img(RELEASE, "guard"), [])
        self.assertNotEqual(self.img(GUARD, "release"), [])
        self.assertNotEqual(self.img(GUARD + [b"release"], "guard"), [])
        self.assertNotEqual(self.img(GUARD, "headset"), [])

    def test_count_filter_is_refused(self):
        self.assertNotEqual(self.img([b"count" if s == b"deny" else s for s in GUARD], "guard"), [])
        self.assertNotEqual(self.img(GUARD + [b"count"], "guard"), [])

    def test_word_inside_a_longer_text_does_not_count(self):
        bad = [b"deny all" if s == b"deny" else s for s in GUARD]
        self.assertNotEqual(self.img(bad, "guard"), [])

    def test_watchdog_image_is_refused(self):
        self.assertTrue(any("WDT" in p for p in self.img(RELEASE + WDT, "release")))

    def test_good_log_passes(self):
        self.assertEqual(self.tool.check_log(LOG, "guard"), [])
        self.assertEqual(self.tool.check_log(LOG.replace(", guard)", ", release)"), "release"), [])
        head = LOG.splitlines()[1].replace("flags=7 actions=11", "flags=3 actions=10")
        self.assertEqual(self.tool.check_log(head, "headset"), [])

    def test_exp3301_log_is_refused(self):
        bad = "\n".join(LOG.splitlines()[1:]).replace("flags=7 actions=11", "flags=3 actions=10")
        bad = bad.replace("amp_getter=1", "amp_getter=0")
        text = " ".join(self.tool.check_log(bad, "guard"))
        for want in ("amp bus", "flags", "actions", "amp_getter"):
            self.assertIn(want, text)

    def test_each_log_fact_is_needed(self):
        for old, new in (("planned (failure=0", "refused (failure=10"), ("failed_mask=0x0", "failed_mask=0x400"),
                         ("skipped_mask=0x0", "skipped_mask=0x1"), ("refused=0", "refused=3"),
                         ("->0x00076a02", "->0x00076a03"), ("page mapped", "page map failed"), ("layout 5", "layout 4"),
                         (", guard)", ", release)"), ("platform=1", "platform=0"), ("armed=1", "armed=0"),
                         ("cadence=1", "cadence=0"), ("cpus=8", "cpus=7"), ("ret=0", "ret=-1"),
                         ("mode=deny", "mode=count")):
            self.assertIn(old, LOG)
            self.assertNotEqual(self.tool.check_log(LOG.replace(old, new), "guard"), [], old)
        self.assertNotEqual(self.tool.check_log("", "guard"), [])
        self.assertNotEqual(self.tool.check_log("", "headset"), [])

    def test_one_bad_boot_in_a_log_with_two_boots_is_refused(self):
        self.assertNotEqual(self.tool.check_log(LOG + LOG.replace("amp_getter=1", "amp_getter=0"), "guard"), [])

    def test_command_line(self):
        with tempfile.TemporaryDirectory() as d:
            d = pathlib.Path(d)
            (d / "s").write_bytes(image(STANDING))
            (d / "good").write_bytes(image(GUARD))
            (d / "bad").write_bytes(image(without(GUARD, b"amp bus")))
            (d / "log").write_text(LOG)
            run = lambda *a: self.tool.main([str(x) for x in a])
            base = ("--level", "guard", "--standing", d / "s")
            self.assertEqual(run(*base, "--log", d / "log", d / "good"), 0)
            self.assertEqual(run(*base, d / "bad"), 1)
            self.assertEqual(run(*base, "--sha256", "0" * 64, d / "good"), 1)
            self.assertEqual(run(*base, d / "missing"), 1)
            self.assertEqual(run("--level", "guard", d / "good"), 1)  # no standing image named


if __name__ == "__main__":
    unittest.main()
