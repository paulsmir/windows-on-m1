"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

The C2PE per-frame join (tools/agx_c2p_etw_join.py) on REAL EXP2996-dx DxgKrnl rows (first 1.5 s, same guest build):
- a FILETIME trace must be corrected by the VSyncDPC QPC stamp (EXP2996: -2.9 ms off without it), so the UMD present
  and the kernel Present meet within tens of microseconds;
- the 184 field 6 is a back-buffer identity in rotation (3 values), not a present id: the join must take the nearest
  same-buffer kernel Present, never the first or last occurrence (a first version reported 4.55 s / 57 ms gaps);
- history tokens are recycled pool pointers: consumption = the first 173 after the token's own 215 (a first version
  matched the first 173 ever and reported 0 displayed presents);
and on synthetic QPC-clock rows: DXGI Present_Start / Present_Stop found by task name in the manifests file,
WAS_STILL_DRAWING and DO_NOT_WAIT counted for the app pid only, C2 wake latency and the last fence signal inside each
deferral attributed by event and pid.
"""
import io
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_c2p_etw_join as J  # noqa: E402

FX = ROOT / "tests" / "fixtures" / "c2p_etw"
HDR = ("Event Name,Type,Event ID,Version,Channel,Level,Opcode,Task,Keyword,PID,TID,Processor Number,Instance ID,"
       "Parent Instance ID,Activity ID,Related Activity ID,Clock-Time,Kernel(ms),User(ms),User Data\n")
MANIFEST = """<?xml version="1.0" encoding="UTF-8"?>
<provider name="Microsoft-Windows-DXGI" guid="ca11c036-0102-4a2d-a6ad-f03cfed5d3c9">
  <tasks><task name="Present" value="1" message=""></task></tasks>
  <events>
    <event value="42" version="1" opcode="1" channel="0" level="4" task="1" keywords="0x1" message=""></event>
    <event value="43" version="1" opcode="2" channel="0" level="4" task="1" keywords="0x1" message=""></event>
  </events>
</provider>
"""


def row(prov, eid, pid, qpc, *fields):
    return f"{prov},Info,{eid},0,0,0,0,0,0x0,0x{pid:08X},0x1,0,,,{{0}},,{qpc},0,0," + ",".join(fields) + "\n"


def run(argv):
    buf = io.StringIO()
    old = sys.stdout
    sys.stdout = buf
    try:
        rc = J.main(argv)
    finally:
        sys.stdout = old
    return rc, buf.getvalue()


def field(out, line_key, name):
    for l in out.splitlines():
        if l.startswith("C2PE_JOIN " + line_key):
            p = l.split()
            return p[p.index(name) + 1]
    raise AssertionError(f"{line_key} {name} not in {out}")


class RealExp2996(unittest.TestCase):
    def test_join_on_real_rows(self):
        rc, out = run(["--umd", str(FX / "exp2996-present-umd.txt"), "--csv", str(FX / "exp2996-dxgkrnl-1500ms.csv"),
                       "--anchor", str(FX / "exp2996-anchor.txt")])
        self.assertEqual(rc, 0, out)
        self.assertIn("C2PE_JOIN_DONE", out)
        corr = float(field(out, "clock", "vsync_correction_us"))
        self.assertTrue(2800 < corr < 3000, out)
        self.assertEqual(field(out, "window_s", "umd_presents"), "78")
        self.assertEqual(field(out, "window_s", "matched"), "76")
        self.assertLess(float(field(out, "window_s", "p50")), 100.0)  # UMD -> kernel Present, microseconds
        self.assertEqual(field(out, "tokens", "displayed"), "74")
        self.assertEqual(field(out, "tokens", "superseded"), "1")
        self.assertEqual(field(out, "tokens", "consumed_by_pid"), "1344")  # dwm.exe on that boot
        self.assertAlmostEqual(float(field(out, "displayed_interval_ms", "median")), 16.726, places=3)

    def test_filetime_needs_anchor(self):
        rc, out = run(["--umd", str(FX / "exp2996-present-umd.txt"), "--csv", str(FX / "exp2996-dxgkrnl-1500ms.csv")])
        self.assertEqual(rc, 1)
        self.assertIn("C2PE_JOIN_FAIL FILETIME clock needs --anchor", out)


class SyntheticQpc(unittest.TestCase):
    def test_dxgi_and_c2_wake(self):
        app, dwm, other, hz = 0x100, 0x200, 0x300, 24000000
        ms = hz // 1000
        K, D = "Microsoft-Windows-DxgKrnl", "Microsoft-Windows-DXGI"
        rows, umd = [], []
        base = 10 ** 9
        for i in range(10):
            t = base + i * 20 * ms
            buf = 0x40000A00 + 0x80 * (i % 3)
            umd.append(f"measure-d3d12-present hr=0x00000000 pid={app} tid=1 session=1 qpc={t} 0 1 31 0 {buf:08x} 0\n")
            rows.append(row(K, 184, app, t + 24, "1", "0x0", "0", "0", "Flip", "0", f"0x{buf:X}", "0x0"))
            rows.append(row(K, 215, app, t + 48, "0xA", f"0xTOK{i % 4}", "D3DKMT_PM_REDIRECTED_FLIP", "0"))
            rows.append(row(K, 173, dwm, t + 5 * ms, "0xA", f"0xTOK{i % 4}", "D3DKMT_PM_REDIRECTED_FLIP", "0"))
            rows.append(row(K, 17, 0, t + 8 * ms, "0xA", "0x0", "0", "0", str(i), str(t + 8 * ms), "0x0", "X", "0"))
            flags = "0x8" if i % 2 else "0x0"
            rows.append(row(D, 42, app, t - 100, "0xSC", flags, "1"))
            rows.append(row(D, 43, app, t + 100, "0xSC", "0x887A000A" if i in (3, 7) else "0x0"))
            rows.append(row(D, 43, other, t + 120, "0xSC", "0x887A000A"))  # another process: not counted
        # two C2 deferrals: the first woken by a GPU signal of pid 4, the second by nothing in its window
        umd.append(f"measure-d3d12-c2-defer hr=0x00000000 pid={app} tid=1 session=1 qpc={base + 30 * ms} 1\n")
        umd.append(f"measure-d3d12-c2-replay hr=0x00000000 pid={app} tid=1 session=1 qpc={base + 31 * ms} 1\n")
        rows.append(row(K, 294, 4, base + 30 * ms + 500, "1", "0xC", "0", "1", "0xF", "7"))
        umd.append(f"measure-d3d12-c2-defer hr=0x00000000 pid={app} tid=1 session=1 qpc={base + 90 * ms} 1\n")
        umd.append(f"measure-d3d12-c2-replay hr=0x00000000 pid={app} tid=1 session=1 qpc={base + 92 * ms} 1\n")
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d)
            (p / "t.csv").write_text(HDR + "".join(sorted(rows, key=lambda r: int(r.split(",")[16]))))
            (p / "u.log").write_text("".join(umd))
            (p / "m.xml").write_text(MANIFEST)
            rc, out = run(["--umd", str(p / "u.log"), "--csv", str(p / "t.csv"), "--manifest", str(p / "m.xml")])
        self.assertEqual(rc, 0, out)
        self.assertEqual(field(out, "window_s", "matched"), "10")
        self.assertEqual(field(out, "dxgi", "present_start"), "10")
        self.assertEqual(field(out, "dxgi", "was_still_drawing"), "2")
        self.assertEqual(field(out, "dxgi", "do_not_wait"), "5")
        self.assertEqual(field(out, "c2_wake_us", "n"), "2")
        self.assertIn("'gpu-signal:pid4': 1", out)
        self.assertIn("'no-signal-in-wait': 1", out)
        self.assertEqual(field(out, "tokens", "consumed_by_pid"), str(dwm))


if __name__ == "__main__":
    unittest.main()
