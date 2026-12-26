"""Host tests of the portable DCP core (drivers/apple-dcp/core).

The fixture holds the mode list and EDID that the DCP of a Mac reported for a
real monitor, the same model as in EXP2477.  The DCP's list and the EDID are
two independent descriptions of that monitor, so each checks the parser of the
other.
"""

import copy
import json
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

from tb_extdisplay.capture_display_data import encode, expand, redact_edid, restore  # noqa: E402

CORE = ROOT / "drivers/apple-dcp/core"
HW = ROOT / "drivers/apple-dcp/hw"
DPTX = ROOT / "drivers/apple-extdisplay/common"
FIXTURE = ROOT / "tests/fixtures/tb-extdisplay/monitor-3440x1440.json"
SWAPS = ROOT / "tests/fixtures/tb-extdisplay/swap-13_5.json"
NO_LIMIT = (16384, 16384, 1 << 62, 0)


def model_inputs(directory):
    """Files with what the coprocessor model says about itself and its monitor."""
    data = json.loads(FIXTURE.read_text())
    monitor = next(d for d in data["displays"] if d["External"])

    def service(name, provider, unit):
        return encode({"EPICName": name, "EPICProviderClass": provider, "EPICUnit": unit})
    inputs = {
        "timings": encode(expand(monitor)),
        "attributes": encode(restore(monitor["DisplayAttributes"])),
        "edid": bytes.fromhex(data["edid"]),
        "link": service("dcpdptx-port-epic", "AppleDCPDPTXRemotePort", 0),
        "av": service("dcpav-service-epic", "DCPAVServiceProxy", 0),
    }
    paths = []
    for name, blob in inputs.items():
        paths.append(directory / name)
        paths[-1].write_bytes(blob)
    return paths


class DcpCoreTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.dir = Path(cls.temp.name)
        cls.binary = cls.dir / "dcp"
        cls.build(ROOT / "tests/dcp_core_test.c", cls.binary)
        cls.data = json.loads(FIXTURE.read_text())
        cls.monitor = next(d for d in cls.data["displays"] if d["External"])
        cls.panel = next(d for d in cls.data["displays"] if not d["External"])
        cls.edid_raw = bytes.fromhex(cls.data["edid"])

    @staticmethod
    def build(source, binary, *flags):
        cc = shutil.which("clang") or shutil.which("cc")
        files = [source, *sorted((CORE / "src").glob("*.c")), *sorted(HW.glob("*.c")),
                 DPTX / "src/axd_dptx.c"]
        subprocess.run([cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *flags,
                        "-Wpedantic", "-Wconversion", "-Wsign-conversion", "-Wshadow",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        "-I", str(CORE / "include"), "-I", str(HW), "-I", str(DPTX / "include"),
                        *[str(f) for f in files], "-o", str(binary)], check=True)

    def run_tool(self, command, blob=None, *extra):
        args = [str(self.binary), command]
        if blob is not None:
            path = self.dir / "input.bin"
            path.write_bytes(blob)
            args.append(str(path))
        run = subprocess.run(args + [str(e) for e in extra], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        return run.stdout.strip()

    def timings(self, elements, limits=NO_LIMIT):
        return json.loads(self.run_tool("timings", encode(elements), *limits))

    def edid(self, raw):
        return json.loads(self.run_tool("edid", raw))

    def test_message_formats(self):
        self.assertEqual(self.run_tool("unit"), "OK")

    def test_real_monitor_list(self):
        elements = expand(self.monitor)
        got = self.timings(elements)
        real = [e for e in elements if not e["IsVirtual"]]
        self.assertEqual((got["total"], got["virtual"], got["incomplete"]), (45, 14, 0))
        self.assertEqual(len(got["timings"]), len(real))
        for out, src in zip(got["timings"], real):
            h, v = src["HorizontalAttributes"], src["VerticalAttributes"]
            self.assertEqual(
                (out["id"], out["w"], out["h"], out["rate"], out["h_total"], out["v_total"],
                 out["h_front"], out["v_front"], out["h_sync"], out["v_sync"],
                 out["h_pos"], out["v_pos"], out["preferred"]),
                (src["ID"], h["Active"], v["Active"], v["PreciseSyncRate"], h["Total"], v["Total"],
                 h["FrontPorch"], v["FrontPorch"], h["SyncWidth"], v["SyncWidth"],
                 h["SyncPolarity"], v["SyncPolarity"], src["IsPreferred"]))
            self.assertEqual(out["score"], src["Score"] | src["IsPreferred"] << 32)
            self.assertEqual(out["colors"],
                             [c["ID"] for c in src["ColorModes"] if not c["IsVirtual"]])

    def test_same_choice_as_the_hardware_run(self):
        # EXP2477 on the target: 45 timings, 3440x1440 at 3930365 / 65536 Hz.
        got = self.timings(expand(self.monitor))
        best = next(t for t in got["timings"] if t["id"] == got["best"])
        self.assertEqual((got["total"], best["w"], best["h"]), (45, 3440, 1440))
        self.assertLessEqual(abs(best["rate"] - 3930365), 1)
        colour = next(c for c in self.monitor["ColorTable"] if c["ID"] == best["sdr8"])
        self.assertEqual((colour["Depth"], colour["PixelEncoding"], colour["EOTF"]), (8, 0, 0))

    def test_older_list_order_starts_with_virtual_modes(self):
        # The first eight modes the target's firmware returned in EXP2477 are
        # the first eight elements here, and all of them are virtual.
        seen = [(640, 480), (800, 600), (1024, 768), (1280, 720), (1280, 768),
                (1280, 1024), (1400, 1050), (1680, 1050)]
        first = self.monitor["TimingElements"][:8]
        self.assertEqual([(e["HorizontalAttributes"]["Active"],
                           e["VerticalAttributes"]["Active"]) for e in first], seen)
        self.assertTrue(all(e["IsVirtual"] and "Score" not in e for e in first))

    def test_mode_list_is_sorted_and_limited(self):
        elements = expand(self.monitor)
        full = self.timings(elements)
        by_id = {t["id"]: t for t in full["timings"]}
        keys = [(by_id[i]["w"] * by_id[i]["h"], by_id[i]["w"], by_id[i]["rate"])
                for i in full["modes"]]
        self.assertEqual(keys, sorted(keys, reverse=True))
        self.assertEqual(len(full["modes"]), 31)
        self.assertEqual((full["duplicate"], full["no_color"], full["interlaced"]), (0, 0, 0))
        # Two lanes of HBR: 5.4 Gbit/s, 80 % payload.  24 bit per pixel.
        bits = 4_320_000_000
        limited = self.timings(elements, (16384, 16384, 1 << 62, bits))
        self.assertEqual(limited["modes"],
                         [i for i in full["modes"] if by_id[i]["clock"] * 24 <= bits])
        self.assertNotIn(full["best"], limited["modes"])
        self.assertTrue(limited["modes"])
        small = self.timings(elements, (1920, 1080, 1 << 62, 0))
        self.assertTrue(all(by_id[i]["w"] <= 1920 and by_id[i]["h"] <= 1080
                            for i in small["modes"]))

    def test_internal_panel_list(self):
        got = self.timings(expand(self.panel))
        self.assertEqual((got["total"], got["virtual"], len(got["modes"])), (6, 0, 6))
        rates = [round(next(t for t in got["timings"] if t["id"] == i)["rate"] / 65536, 2)
                 for i in got["modes"]]
        self.assertEqual(rates, [120.0, 60.0, 59.94, 50.0, 48.0, 47.95])

    def test_one_bad_element_does_not_cost_the_list(self):
        def damaged(change):
            elements = expand(self.monitor)
            target = next(e for e in elements if e["ID"] == 55)
            change(target)
            return self.timings(elements)

        def drop(key):
            return lambda e: e.pop(key)

        changes = {
            "no score": drop("Score"), "no id": drop("ID"),
            "no vertical": drop("VerticalAttributes"),
            "wrong type": lambda e: e.update(ID="55"),
            "negative": lambda e: e.update(ID=-1),
            "zero rate": lambda e: e.update(
                VerticalAttributes=dict(e["VerticalAttributes"], PreciseSyncRate=0)),
            "active over total": lambda e: e.update(
                HorizontalAttributes=dict(e["HorizontalAttributes"], Active=9000)),
            "sync outside blanking": lambda e: e.update(
                HorizontalAttributes=dict(e["HorizontalAttributes"], SyncWidth=200)),
        }
        for name, change in changes.items():
            with self.subTest(name):
                got = damaged(change)
                self.assertEqual((got["incomplete"], len(got["modes"])), (1, 30))
                self.assertNotEqual(got["best"], 55)
        with self.subTest("no colours"):
            got = damaged(drop("ColorModes"))
            self.assertEqual((got["no_color"], len(got["modes"])), (1, 30))
        with self.subTest("unknown nested data"):
            got = damaged(lambda e: e.update(New={"a": [{"b": [1, True, b"xyz"]}, []]}))
            self.assertEqual(len(got["modes"]), 31)

    def test_duplicates_and_interlaced(self):
        elements = expand(self.monitor)
        twin = copy.deepcopy(next(e for e in elements if e["ID"] == 55))
        twin.update(ID=200, Score=twin["Score"] + 1)
        elements.append(twin)
        next(e for e in elements if e["ID"] == 77)["IsInterlaced"] = True
        got = self.timings(elements)
        self.assertEqual((got["duplicate"], got["interlaced"], got["best"]), (1, 1, 200))
        self.assertNotIn(55, got["modes"])
        self.assertNotIn(77, got["modes"])

    def test_deep_colour_choice(self):
        # This monitor has no real 10 bit mode, so one timing gets some.
        elements = expand(self.monitor)
        table = {c["ID"]: c for c in self.monitor["ColorTable"]}
        base = dict(table[82], Depth=10)
        added = [dict(base, ID=90, PixelEncoding=2, Score=9), dict(base, ID=91, Score=5),
                 dict(base, ID=92, Score=6, DynamicRange=1), dict(base, ID=93, Score=6),
                 dict(base, ID=94, EOTF=2), dict(base, ID=95, EOTF=2, PixelEncoding=9, Score=1 << 30)]
        table.update({c["ID"]: c for c in added})
        target = next(e for e in elements if e["ID"] == 55)
        target["ColorModes"] = target["ColorModes"] + [restore(c) for c in added]
        got = self.timings(elements)
        chosen = next(t for t in got["timings"] if t["id"] == 55)
        self.assertEqual((chosen["sdr8"], chosen["sdr10"], chosen["pq10"]), (82, 93, 94))
        for timing in got["timings"]:
            for field, depth, curve in (("sdr8", 8, 0), ("sdr10", 10, 0), ("pq10", 10, 2)):
                usable = [table[c] for c in timing["colors"]
                          if table[c]["Depth"] == depth and table[c]["EOTF"] == curve
                          and table[c]["PixelEncoding"] in (0, 1, 2, 3)]
                if not usable:
                    self.assertEqual(timing[field], -1)
                    continue
                order = {0: 0, 2: 1, 3: 2, 1: 3}
                want = min(usable, key=lambda c: (order[c["PixelEncoding"]], -c["Score"],
                                                    c["DynamicRange"]))
                self.assertEqual(timing[field], want["ID"])

    def test_attributes(self):
        blob = encode(restore(self.monitor["DisplayAttributes"]))
        self.assertEqual(json.loads(self.run_tool("attributes", blob)), [80, 33, 3440, 1440])

    def test_edid_against_the_dcp_attributes(self):
        got = self.edid(self.edid_raw)
        want = self.monitor["DisplayAttributes"]
        self.assertEqual(got["vendor"], want["ProductAttributes"]["ManufacturerID"])
        self.assertEqual(got["product"], want["ProductAttributes"]["ProductID"])
        self.assertEqual(got["name"], want["ProductAttributes"]["ProductName"])
        self.assertEqual(got["cm"], [want["MaxHorizontalImageSize"],
                                     want["MaxVerticalImageSize"]])
        self.assertEqual(got["range"][:2], [want["MinimumRefreshRate"],
                                            want["MaximumRefreshRate"]])
        chroma = want["Chromaticity"]
        points = [chroma["Red"], chroma["Green"], chroma["Blue"], want["DefaultWhitePoint"]]
        self.assertEqual([c * 64 for c in got["chroma"]],
                         [p[axis] for p in points for axis in ("X", "Y")])
        self.assertEqual(got["gamma"], round(want["DefaultWhitePoint"]["Gamma"] / 65536 * 100))
        self.assertEqual((got["bad"], got["unknown"], got["truncated"]), (0, 0, 0))

    def test_edid_against_the_dcp_modes(self):
        got = self.edid(self.edid_raw)
        real = [e for e in self.monitor["TimingElements"] if not e["IsVirtual"]]
        self.assertEqual({e["CEAShortID"] for e in real if e.get("CEAShortID")},
                         set(got["vics"]))

        def size_rate(e):
            return (e["HorizontalAttributes"]["Active"], e["VerticalAttributes"]["Active"],
                    e["VerticalAttributes"]["PreciseSyncRate"])
        detailed = {tuple(t[:2]): t[2] for t in got["detailed"]}
        simple = {tuple(s) for s in got["simple"]}
        for element in real:
            if element.get("CEAShortID"):
                continue
            width, height, rate = size_rate(element)
            with self.subTest(size=(width, height), rate=rate / 65536):
                near = any(t[0] == width and t[1] == height and abs(t[2] - rate) < 66
                           for t in got["detailed"])
                self.assertTrue(near or (width, height, round(rate / 65536)) in simple)
        self.assertIn((3440, 1440), detailed)
        # The monitor can do 100 Hz, the DCP does not offer it: the EDID alone
        # must never add a mode.
        self.assertTrue(any(t[0] == 3440 and round(t[2] / 65536) == 100 for t in got["detailed"]))
        self.assertFalse(any(size_rate(e)[2] >> 16 >= 90 for e in real))
        first = got["detailed"][0]
        best = next(e for e in real if e["ID"] == 55)
        h, v = best["HorizontalAttributes"], best["VerticalAttributes"]
        self.assertEqual(first[3:11], [h["Total"], v["Total"], h["FrontPorch"], h["SyncWidth"],
                                       v["FrontPorch"], v["SyncWidth"], h["SyncPolarity"],
                                       v["SyncPolarity"]])

    def test_edid_damage(self):
        raw = bytearray(self.edid_raw)
        raw[140] ^= 1
        got = self.edid(bytes(raw))
        self.assertEqual((got["bad"], got["vics"]), (1, []))
        self.assertEqual(got["name"], "C34J79x")
        self.assertTrue(self.edid(self.edid_raw[:128])["truncated"])
        raw = bytearray(self.edid_raw)
        raw[20] ^= 1
        self.assertIsNone(self.edid(bytes(raw)))
        self.assertIsNone(self.edid(self.edid_raw[:127]))
        raw = bytearray(self.edid_raw)
        raw[128] = 0x70
        raw[255] = -sum(raw[128:255]) & 0xFF
        self.assertEqual(self.edid(bytes(raw))["unknown"], 1)

    def test_fuzz(self):
        self.assertGreater(int(self.run_tool("fuzz-timings", encode(expand(self.monitor)))), 100)
        self.assertGreater(int(self.run_tool("fuzz-edid", self.edid_raw)), 1000)

    def test_against_the_coprocessor_model(self):
        # Whole life of a display, then the same with every fault at every
        # place.  See tests/dcp_model_test.c for what this proves.
        paths = model_inputs(self.dir)
        for name, flags in (("simple", ()), ("registers", ("-DON_REGISTERS",))):
            with self.subTest(name):
                binary = self.dir / f"model-{name}"
                self.build(ROOT / "tests/dcp_model_test.c", binary, *flags)
                run = subprocess.run([str(binary), *map(str, paths)], capture_output=True,
                                     text=True)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr[-3000:])
                self.assertTrue(run.stdout.endswith("OK\n"), run.stdout)
                sys.stderr.write(f"\n{name}\n{run.stdout}")

    def test_table_of_the_pipes(self):
        binary = self.dir / "table"
        self.build(ROOT / "tests/dcp_table_test.c", binary)
        run = subprocess.run([str(binary)], capture_output=True, text=True)
        self.assertEqual((run.returncode, run.stdout), (0, "OK\n"), run.stderr[-3000:])

    def test_registers_tables_and_frames(self):
        # Fake registers with a DART walker of its own, and the frame message
        # byte for byte against m1n1's builder, which works on the panel.
        binary, swaps = self.dir / "hw", self.dir / "swaps"
        self.build(ROOT / "tests/dcp_hw_test.c", binary)
        run = subprocess.run([str(binary), str(swaps)], capture_output=True, text=True)
        self.assertEqual((run.returncode, run.stdout), (0, "OK\n"), run.stderr[-3000:])
        want = json.loads(SWAPS.read_text())
        size, blob = want["size"], swaps.read_bytes()
        self.assertEqual(len(blob), 2 * size * len(want["swaps"]))
        for i, runs in enumerate(want["swaps"]):
            expected = bytearray(size)
            for offset, data in runs.items():
                data = bytes.fromhex(data)
                expected[int(offset, 16):int(offset, 16) + len(data)] = data
            got = blob[i * size:(i + 1) * size]
            wrong = [hex(n) for n in range(size) if got[n] != expected[n]]
            self.assertEqual(wrong, [], f"picture {i}")
            # The external pipe differs only in these fields; values from Asahi
            # (plane.c, iomfb_template.c), no reference bytes exist.
            changed = {0x40: 8, 0x48: 8, 0x2e7: 8, 0x2ef: 4, 0x2f3: 1}
            for layer in range(2 if i >= 2 else 1):
                changed.update({0x468 + layer * 0x22c + 20: 1, 0x468 + layer * 0x22c + 25: 2})
            for offset, length in changed.items():
                expected[offset:offset + length] = bytes(length)
            for layer in range(2 if i >= 2 else 1):
                expected[0x468 + layer * 0x22c + 25] = 1
            if i in (1, 3):
                expected[0x10c:0x110] = bytes.fromhex("000000ff")
            got = blob[(i + 4) * size:(i + 5) * size]
            wrong = [hex(n) for n in range(size) if got[n] != expected[n]]
            self.assertEqual(wrong, [], f"external picture {i}")

    def test_fixture_names_no_single_monitor(self):
        text = FIXTURE.read_text()
        self.assertIsNone(re.search(r"serial|uuid|WeekOf|YearOf", text, re.I))
        self.assertEqual(self.edid_raw[12:18], bytes(6))
        self.assertEqual(redact_edid(self.edid_raw), self.edid_raw)

    def test_core_is_portable(self):
        # No operating system, register or machine names in the shared code.
        banned = re.compile(r"\b(j\d{3}|t[68]\d{3}|m[1-5]\b|ntddk|wdm\.h|windows\.h|"
                            r"malloc|0x2[0-9a-f]{8})\b", re.I)
        for path in sorted(CORE.rglob("*.[ch]")):
            code = re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S)
            self.assertIsNone(banned.search(code), path)


if __name__ == "__main__":
    unittest.main()
