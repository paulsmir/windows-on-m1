"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The 15.7.8 vs 13.5 work-item diff must (1) keep fields aligned across a word that exists on one side only (the 15.7.8
layout inserts words: a misalignment would report every later field as a value difference), (2) report a changed
constant as VALUE const and a zero-vs-set field as PRESENCE, (3) never call two different allocations of the same pointer
a parameter difference (ADDR), (4) split a microsequence at the op headers of its own firmware's table (13.5: 0x22..0x25,
Timestamp 0x80000019/0x19, Retire 0x40000018; 15.7.8: 0x05..0x08, 0x80000003/0x03, 0x40000002) and (5) find the item size
of the side whose layout is unknown from the repeated next-item header. With the EXP3005/EXP2997 captures present it also
pins the findings the GPU-line report is built on.
"""
import os
import pathlib
import struct
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_wic_fielddiff as f  # noqa: E402

LOCAL = pathlib.Path("/Volumes/pwdev/public_windows/.local")


def blob(words):
    return b"".join(struct.pack("<I", x & 0xffffffff) for x in words)


def fmap(fields, size):
    return {"size": size, "fields": [list(x) for x in fields]}


class Align(unittest.TestCase):
    def test_insert_keeps_later_fields_aligned(self):
        # ours: magic, ptr(lo,hi), constA, constB ; apple: magic, ptr, INSERTED, constA', constB. constB is kept below
        # 0x10: a (counter, 0x10..0xff) word pair is pointer-shaped by design (GPU VAs 0x10_0000_0000..)
        ours, apple = [], []
        for k in range(6):
            p = 0xffffffa0_00400000 + 0x40 * k
            ours.append(blob([1, p, p >> 32, 0x1c, 0x3]))
            q = 0xffffffa0_c0500000 + 0x80 * k
            apple.append(blob([1, q, q >> 32, 0x1000 + k, 0x20, 0x3]))
        m = fmap([(0, 4, "magic"), (4, 8, "ptr"), (12, 4, "a"), (16, 4, "b")], 20)
        out = open(os.devnull, "w")
        rows, inserts, _ = f.diff_struct("t", m, apple, ours, 24, out)
        r = {x[0]: x for x in rows}
        self.assertEqual(r["magic"][4], "SAME")
        self.assertEqual(r["ptr"][4], "ADDR")
        self.assertEqual((r["a"][2], r["a"][4], r["a"][5]), (16, "VALUE", "const"))
        self.assertEqual((r["b"][2], r["b"][4]), (20, "SAME"))
        self.assertEqual([[4 * i for i in run] for run in inserts], [[12]])

    def test_presence_and_value_classes(self):
        self.assertEqual(f.classify([0, 0], [5, 5], 4), ("PRESENCE", "apple_zero"))
        self.assertEqual(f.classify([7], [0], 4), ("PRESENCE", "ours_zero"))
        self.assertEqual(f.classify([1, 2], [3], 4), ("VALUE", "varies"))
        self.assertEqual(f.classify([0x15_a984_c800], [0x11_fe8c_0000], 8), ("ADDR", ""))


class Ops(unittest.TestCase):
    def seq(self, codes, ts_first, ts_second, retire, spans):
        words = []
        for code, span in zip((codes[0], ts_first, ts_second, codes[1], retire), spans):
            words += [code] + [0x11111111] * (span // 4 - 1)
        return blob(words)

    def test_split_both_tables(self):
        v13 = self.seq((0x22, 0x23), 0x80000019, 0x19, 0x40000018, (0x18c, 0x40, 0x3c, 0x94, 8))
        self.assertEqual(f.split_ops(v13, f.OPS_V13, f.SEQ["TA"]), [0, 0x18c, 0x1cc, 0x208, 0x29c])
        v15 = self.seq((0x07, 0x08), 0x80000003, 0x03, 0x40000002, (0x1b4, 0x40, 0x3c, 0xb4, 8))
        self.assertEqual(f.split_ops(v15, f.OPS_V15, f.SEQ["3D"]), [0, 0x1b4, 0x1f4, 0x230, 0x2e4])
        # a 13.5 sequence does not parse with the 15.7.8 table
        self.assertIsNone(f.split_ops(v13, f.OPS_V15, f.SEQ["TA"]))

    def test_detect_size(self):
        items = []
        for k in range(4):
            first = blob([0, 0x100 + k, 0, 5]) + bytes(0x640 - 16)
            nxt = blob([0, 0x200 + k, 0, 5]) + bytes(0x1000 - 0x640 - 16)
            items.append(first + nxt)
        self.assertEqual(f.detect_size(items), 0x640)


@unittest.skipUnless((LOCAL / "analysis/wicdiff/fieldmap-v13_5-g13.json").exists() and
                     (LOCAL / "experiments/EXP3005-pathb5/evidence/pathb5/out/wic-104616-a1.bin").exists(),
                     "EXP3005 / EXP2997 captures not present")
class Captures(unittest.TestCase):
    def run_diff(self, **key):
        import io
        import json
        fm = json.load(open(LOCAL / "analysis/wicdiff/fieldmap-v13_5-g13.json"))
        out = io.StringIO()
        f.run(fm, str(LOCAL / "experiments/EXP3005-pathb5/evidence/pathb5/out/wic-104616-a1.bin"),
              str(LOCAL / "experiments/EXP2997-wicd/evidence/gate/wicdump-2997.bin"), out, key)
        return out.getvalue()

    def test_shadow_pass_findings(self):
        o = self.run_diff(TA=(4095, 4095), **{"3D": (16384,)})
        self.assertIn("ours 0x61c bytes, apple 0x640 bytes", o)
        self.assertIn("ours 0x974 bytes, apple 0x9c0 bytes", o)
        line = lambda name: next(x for x in o.splitlines() if f" {name} " in x)
        self.assertIn("VALUE", line("tvb_size"))
        self.assertIn("ours={0x4000}", line("tvb_size"))
        self.assertIn("apple={0x80045}", line("struct_2.depth_flags"))
        self.assertIn("ours={0x1012}", line("struct_1.store_pipeline_bind"))
        # the tiling parameters themselves are identical
        self.assertTrue(line("tiling_params.tile_count").lstrip().startswith("SAME"))


if __name__ == "__main__":
    unittest.main()
