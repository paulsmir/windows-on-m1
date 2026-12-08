"""test_g3_private_phase_decode.py (package 3064): Wom1G3PrivatePhase v1 decoder on a real-shaped row: the EXP3130 p1 frame-2 ACQUIRE
(1280x720, 383835 us; UMD row qpc / pid as in the log) with a plausible phase split, the first-four table of the start's five slow
ACQUIREs (54.3 / 383.8 / 36.3 / 12.4 ms), the 5 % sum rule on both sides, the UMD tie and the size / version refusals."""
import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import agx_g3_private_phase_decode as D  # noqa: E402

HZ = 24_000_000


def build(us8, total, seq=2, pid=7892, qpc_exit=28340071019, first=None, version=1, size=216):
    rec = struct.pack("<QQ5I9I5II", qpc_exit - total * HZ // 1_000_000, qpc_exit, seq, pid, 1280 | (720 << 16), 0, 0,
                      *us8, total, 3, 1, 0, 0, 0, 0)
    fr = b""
    for f in (first or []):
        fr += struct.pack("<4I", *f)
    fr += b"\0" * (64 - len(fr))
    sums = struct.pack("<5Q", total + 54300 + 36300 + 24400, us8[0], us8[1], us8[3], us8[6])
    b = struct.pack("<4I", version, size, 5, 0) + rec + fr + sums
    return b


SPLIT = [2100, 301000, 900, 52000, 40, 0, 21500, 4100]   # wait, tvb_grow, trim, tables, scene_obj, heap_grow, prepare, map: sum 381640


class T(unittest.TestCase):
    def test_layout_and_sum_pass(self):
        b = build(SPLIT, 383835, first=[(1, 1280 | 720 << 16, 54300, ((3 << 12 | 600) << 16) | (6 << 12 | 150)),
                                        (2, 1280 | 720 << 16, 383835, ((1 << 12 | 4095) << 16) | (3 << 12 | 812))])
        self.assertEqual(len(b), 216)
        d = D.decode(b)
        r = d["slowest"]
        self.assertEqual((r["w"], r["h"], r["seq"], r["pid"]), (1280, 720, 2, 7892))
        self.assertEqual(r["us"]["tvb_grow"], 301000)
        ok, att, un = D.sum_rule(r)
        self.assertTrue(ok)
        self.assertEqual(un, 383835 - sum(SPLIT))
        self.assertEqual(d["first"][0]["top"][0][0], "tables")
        self.assertEqual(d["first"][1]["top"][0], ("tvb_grow", 4095 * 64))

    def test_sum_fail_above_5pct(self):
        low = list(SPLIT)
        low[1] = 250000                       # 51000 us unattributed = 13 %
        ok, _, _ = D.sum_rule(D.decode(build(low, 383835))["slowest"])
        self.assertFalse(ok)

    def test_umd_tie(self):
        r = D.decode(build(SPLIT, 383835))["slowest"]
        row = ("measure-scene-escape hr=0x00000000 pid=7892 tid=6524 session=1 qpc=28340072000 00000001 0005db5b 00000500 000002d0 "
               "00002020 00000101 00000000")
        self.assertTrue(D.match_umd(r, row, HZ)[0])
        self.assertFalse(D.match_umd(r, row.replace("pid=7892", "pid=1"), HZ)[0])
        self.assertFalse(D.match_umd(r, row.replace("qpc=28340072000", "qpc=28341000000"), HZ)[0])

    def test_v2_tail_per_process(self):
        """v2: the 216-byte v1 layout + a 40-byte tail (one process per receipt, TvbGrow internals of the slowest ACQUIRE)."""
        v1 = build(SPLIT, 383835, version=2, size=256)
        b = v1 + struct.pack("<2I4Q", 7892, 3, 1024, 420000, 50000, 0)
        self.assertEqual(len(b), 256)
        d = D.decode(b)
        self.assertEqual(d["version"], 2)
        self.assertEqual(d["tail"], {"current_pid": 7892, "resets": 3, "tvb_blocks": 1024, "tvb_lease_us": 420000,
                                     "tvb_broker_us": 50000})
        self.assertEqual(d["slowest"]["us"]["tvb_grow"], 301000)
        with self.assertRaises(ValueError):
            D.decode(v1 + b"\0" * 32)                   # v2 header with a short tail
        with self.assertRaises(ValueError):
            D.decode(build(SPLIT, 383835) + b"\0" * 40)  # v1 header with 256 bytes

    def test_refusals(self):
        with self.assertRaises(ValueError):
            D.decode(build(SPLIT, 383835)[:-8])
        with self.assertRaises(ValueError):
            D.decode(build(SPLIT, 383835, version=2))


if __name__ == "__main__":
    unittest.main()
