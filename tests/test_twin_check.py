"""twin_check.py: coverage instead of a sample count (architect ruling on EXP3005, 2026-11-27)."""
import datetime as dt
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "tools", "macos_cpuload"))
import twin_check  # noqa: E402

TZ = dt.timezone(dt.timedelta(hours=1))
T0 = dt.datetime(2026, 11, 27, 10, 0, 0, tzinfo=dt.timezone.utc)


def iso(t):
    return t.astimezone(dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def write_block(folder, tag, start, n, step, freq_at, pressure_at=lambda i: "Nominal", gap_at=None, power_at=lambda i: 9000,
                load_s=600):
    """powermetrics starts 5 s before LOAD_START (as run-twin.sh does); n samples every `step` seconds."""
    lines = []
    t = start - dt.timedelta(seconds=5)
    for i in range(n):
        t = t + dt.timedelta(seconds=step + (4.5 if gap_at == i else 0.0))
        stamp = t.astimezone(TZ).strftime("%a %b %d %H:%M:%S %Y %z")
        lines += ["*** Sampled system activity (%s) (%.2fms elapsed) ***" % (stamp, step * 1000), "",
                  "**** Processor usage ****", "",
                  "E-Cluster HW active frequency: 2064 MHz",
                  "P-Cluster HW active frequency: %d MHz" % freq_at(i),
                  "CPU Power: %d mW" % power_at(i), "",
                  "**** Thermal pressure ****", "", "Current pressure level: %s" % pressure_at(i), ""]
    with open(os.path.join(folder, "powermetrics-%s.txt" % tag), "w") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(folder, "run.log"), "a") as f:
        f.write("%s LOAD_START %s threads=4\n" % (iso(start), tag))
        f.write("%s LOAD_END %s\n" % (iso(start + dt.timedelta(seconds=load_s)), tag))


def run(folder):
    return twin_check.main([folder])


class TwinCheck(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp()

    def all8(self, **kw):
        write_block(self.d, "all8", T0 + dt.timedelta(hours=1), 601, 1.016, kw.pop("freq", lambda i: 2988), **kw)

    def test_exp3005_shape_599_samples_full_coverage_is_no_throttle(self):
        # 599 samples at 1.018 s span 5 s before LOAD_START .. ~5 s after LOAD_END: the old n>=600 proxy said INCOMPLETE
        write_block(self.d, "p4", T0, 599, 1.018, lambda i: 2988)
        self.all8()
        self.assertEqual(run(self.d), 0)

    def test_gap_over_3s_is_incomplete(self):
        write_block(self.d, "p4", T0, 599, 1.018, lambda i: 2988, gap_at=300)
        self.all8()
        self.assertEqual(run(self.d), 2)

    def test_last_sample_before_load_end_is_incomplete(self):
        write_block(self.d, "p4", T0, 590, 1.0, lambda i: 2988)  # ends ~5 s before LOAD_END
        self.all8()
        self.assertEqual(run(self.d), 2)

    def test_frequency_drop_is_throttles(self):
        write_block(self.d, "p4", T0, 615, 1.0, lambda i: 2988 if i < 200 else 2800)
        self.all8()
        self.assertEqual(run(self.d), 3)

    def test_one_non_nominal_sample_is_throttles(self):
        write_block(self.d, "p4", T0, 615, 1.0, lambda i: 2988, pressure_at=lambda i: "Moderate" if i == 400 else "Nominal")
        self.all8()
        self.assertEqual(run(self.d), 3)

    def test_all8_onset_and_power_printed(self):
        write_block(self.d, "p4", T0, 615, 1.0, lambda i: 2988)
        self.all8(freq=lambda i: 2988 if i < 250 else 2831, power_at=lambda i: 12000 if i < 250 else 10500)
        import io
        import contextlib
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            self.assertEqual(run(self.d), 0)
        out = buf.getvalue()
        self.assertIn("all8_onset: +", out)
        sec = int(out.split("all8_onset: +")[1].split("s")[0])
        self.assertTrue(240 <= sec <= 250, out)
        self.assertIn("after: n=", out)


if __name__ == "__main__":
    unittest.main()
