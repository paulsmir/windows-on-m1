"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

tools/agx_asct_verdict.py reads the m1n1-asct trace of the KIT-H1RWT drill and must apply the readings registered before
the run (H1RW-WARM-RESTART-CAUSE.md, ab36a91ec) plus INVALID:
- the window closed before the RUN set, or fewer than 2 CPU_STATUS samples after it, or the arm expired: INVALID, never C1;
- the RUN set is the first RUN-setting CPU_CONTROL write AFTER the stop's RUN clear (the stop's own RMW write is not it);
- C2 (read-back bit 4 = 0) is decided before C3 / C1; C3 = STOPPED seen after the RUN set; C1 = no RUNNING, no STOPPED and
  no POP after it; RUNNING seen = OTHER (no cause named);
- the C1 quiesced clause is NOT_SAMPLED when no +0x48 read precedes the RUN clear (our stop path reads none);
- the line format is the one hv_asc_trace.c prints (printf formats copied below), and the LAST record of a log counts.
"""
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_asct_verdict as V  # noqa: E402

EXP3052 = next((p / 'experiments/EXP3052-h1rwt/evidence/tdrh1/fulllog-drill.log' for p in (ROOT / '.local', ROOT.parents[2] / '.local')
                if (p / 'experiments/EXP3052-h1rwt/evidence/tdrh1/fulllog-drill.log').exists()), pathlib.Path('/nonexistent'))

# hv_asc_trace.c print_record / asct_summary formats (m1n1 e15b41cb image 91cbc47e)
EV_FMT = "ASCT ev %u t_us=%lu kind=%u off=0x%x val=0x%lx aux=0x%lx"
SUM_FMT = ("ASCT summary state=%u end=%s events=%u dropped=%u w44=%u reached=%u r44=%u r48=%u inbox=%u pops=%u "
           "trapped=%lu handler_us_max=%lu handler_us_mean=%lu")


def log(events, end="runclear+200ms", dropped=0):
    lines = ["HV: ASCT ready gfx-asc=0x206400000 (pages +0x0, +0x8000 split; not armed)"]
    for i, (t, kind, off, val, aux) in enumerate(events):
        lines.append(EV_FMT.replace("%u", "{}", 1).replace("%lu", "{}", 1).replace("%u", "{}", 1)
                     .replace("%x", "{:x}", 1).replace("%lx", "{:x}", 1).replace("%lx", "{:x}", 1)
                     .format(i, t, kind, off, val, aux))
    lines.append("HV: " + SUM_FMT.replace("%u", "{}", 1).replace("%s", "{}", 1).replace("%u", "{}", 1)
                 .replace("%u", "{}", 1).format(3, end, len(events), dropped).replace("%u", "0").replace("%lu", "0"))
    return "\n".join(lines) + "\n"


STOP = [(0, 1, 0x8800, 0x00B0000000000010, 0), (1, 1, 0x8808, 0, 0), (900, 4, 0x8838, 0x00B0000000000010, 0),
        (950, 1, 0x8800, 0x0060000000000010, 0), (952, 1, 0x8808, 0, 0), (1800, 4, 0x8838, 0x0070000000000010, 0),
        (1810, 2, 0x44, 0x10, 0), (1811, 1, 0x44, 0x0, 0), (1812, 3, 0x44, 0x0, 0x0), (1813, 2, 0x44, 0x0, 0)]


def warm(status, readback=0x10, pops=()):
    ev = STOP + [(35000, 2, 0x44, 0x0, 0), (35001, 1, 0x44, 0x10, 0), (35002, 3, 0x44, readback, 0x10)]
    ev += [(35003 + k, 2, 0x48, s, 0) for k, s in enumerate(status)]
    ev += [(36000 + k, 4, 0x8838, p, 0) for k, p in enumerate(pops)]
    return ev


class AsctVerdict(unittest.TestCase):
    def run_log(self, text):
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d) / "full.log"
            p.write_text(text)
            events, summary = V.parse(p.read_text())
        return V.verdict(events or [], summary)

    def test_c1_wake_missing_and_write_reached(self):
        o, f = self.run_log(log(warm([0x0] * 40)))
        self.assertEqual(o, "C1", f)
        self.assertIs(f["write_reached"], True)
        self.assertEqual(f["c1_quiesced_clause"], "NOT_SAMPLED")
        self.assertEqual((f["run_set_t_us"], f["status_samples_after"]), (35001, 40))

    def test_c2_write_lost_is_decided_first(self):
        o, f = self.run_log(log(warm([0x2] * 10, readback=0x0)))   # STOPPED too, but the write did not land
        self.assertEqual(o, "C2", f)
        self.assertIs(f["write_reached"], False)

    def test_c3_stopped_latched(self):
        o, f = self.run_log(log(warm([0x0, 0x2, 0x2])))
        self.assertEqual(o, "C3", f)

    def test_invalid_window_closed_before_run_set(self):
        o, f = self.run_log(log(STOP))
        self.assertEqual(o, "INVALID")
        self.assertIn("closed before the RUN set", f["why"])

    def test_invalid_fewer_than_two_samples(self):
        o, f = self.run_log(log(warm([0x0])))
        self.assertEqual(o, "INVALID")
        self.assertIn("1 CPU_STATUS sample", f["why"])

    def test_invalid_no_start_and_no_record(self):
        self.assertEqual(self.run_log(log([], end="no-start-10s"))[0], "INVALID")
        self.assertEqual(self.run_log("HV: nothing here\n")[0], "INVALID")

    def test_other_when_running_seen_or_pop(self):
        self.assertEqual(self.run_log(log(warm([0x0, 0x1, 0x1])))[0], "OTHER")
        self.assertEqual(self.run_log(log(warm([0x0, 0x0], pops=[0x0010000000000000])))[0], "OTHER")

    def test_quiesced_clause_evaluated_when_sampled(self):
        ev = STOP[:6] + [(1805, 2, 0x48, 0x0, 0)] + STOP[6:] + warm([0x0, 0x0])[len(STOP):]
        o, f = self.run_log(log(ev))
        self.assertEqual(o, "C1")
        self.assertEqual(f["c1_quiesced_clause"], "EVALUATED bit0=0")

    def test_status_values_print_in_hex(self):
        # EXP3052 correction (2026-12-02): the decimal list [40] was misread as CPU_STATUS 0x40; it was 0x28
        o, f = self.run_log(log(warm([0x28, 0x28])))
        self.assertEqual(o, "C1")
        self.assertEqual(f["status_values"], "0x28")

    @unittest.skipUnless(EXP3052.exists(), "EXP3052 evidence not on this host")
    def test_real_exp3052_record_reads_0x28(self):
        with open(EXP3052, errors="ignore") as fh:
            events, summary = V.parse(fh.read())
        o, f = V.verdict(events, summary)
        self.assertEqual(o, "C1")
        self.assertEqual((f["status_samples_after"], f["status_values"], f["pops_after"]), (74, "0x28", 0))

    def test_last_record_counts(self):
        o, _ = self.run_log(log(warm([0x2, 0x2])) + log(warm([0x0, 0x0])))
        self.assertEqual(o, "C1")


if __name__ == "__main__":
    unittest.main()
