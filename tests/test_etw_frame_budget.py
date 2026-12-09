"""T5 (gpu-line-etw-provider-plan.md): the ETW frame-budget decoder.

Real bugs these invariants catch:
- the ETW decoder and agx_gpu_frame_breakdown.py disagreeing on the same
  run (the K1 acceptance would then test the decoder, not the driver);
- internal present blits (no UMD batch) or a foreign process's jobs leaking
  into the application's frames, or a failed job keeping firmware stamps;
- a dropped JobDone, a fence mapped to the wrong job, a clock offset
  between the two sources, or shifted presents passing the comparison;
- a dump of another provider or an older schema decoded silently.

One synthetic job model (fences, QPC stamps, firmware stamps = QPC + a
constant offset as EXP1112) is written both as the UMD measurement log rows
(as umd_gpuva_windows.c writes them from the KMD completion ring) and as an
agx_etl_dump v1 file of the JobDone/FrameMark events the KMD and UMD write.
"""
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_etw_frame_budget as etw  # noqa: E402
import agx_etw_schema as schema  # noqa: E402

HZ = 24_000_000
OFFSET = 5_000_000  # firmware ticks - QPC
APP, DWM = 7, 4
MS = HZ // 1000
PHASE = {n: i for i, n in enumerate(schema.PHASES)}


def model(frames=40):
    """Jobs in completion order and present QPCs of the application."""
    jobs, presents, fence, t = [], [], 100, 10 * HZ
    for n in range(frames):
        presents.append(t)
        cursor = t + MS // 10
        layout = [("C", 3.0), ("R", 4.0), ("C", 0.03), ("R", 0.5), ("R", 9.0)]
        if n % 5 == 2:
            layout.insert(2, ("DWM", 0.8))
        if n % 7 == 3:
            layout.insert(1, ("BLIT", 0.2))
        for i, (kind, ms) in enumerate(layout):
            fence += 1
            length = int(ms * MS)
            start = cursor + MS // 20
            end = start + length
            j = dict(fence=fence, pid=DWM if kind == "DWM" else APP,
                     compute=kind in ("C", "BLIT"), umd=kind != "BLIT",
                     failed=(n == 11 and i == 0), sub=cursor - MS // 2,
                     before=cursor, after=cursor + MS // 40,
                     start_q=start, end_q=end, isr=end + MS // 50, dpc=end + MS // 25,
                     cmp=end + MS // 10)
            if not j["compute"]:
                j["prelude"] = (start, start + length // 5)
                j["ta_end"] = start + length // 2
            jobs.append(j)
            cursor = j["cmp"]
        t = max(t + 27 * MS, cursor + MS)
    presents.append(t)
    return jobs, presents


def u64(v):
    return [v & 0xffffffff, v >> 32]


def umd_line(tag, pid, qpc, words):
    return "%s hr=0x00000000 pid=%d tid=1 session=1 qpc=%d %s\n" % (
        tag, pid, qpc, " ".join("%08x" % w for w in words))


def umd_log(jobs, presents):
    out, seq = [], 0
    for j in jobs:
        if not j["umd"]:
            continue
        seq += 1
        kind = 2 if j["compute"] else 1
        status = 1 if j["failed"] else 0
        start = end = ta_s = ta_e = 0
        if not status:
            start, end = j["start_q"] + OFFSET, j["end_q"] + OFFSET
            if not j["compute"]:
                start = j["ta_end"] + OFFSET  # the 3D pair starts after the TA
                ta_s, ta_e = j["start_q"] + OFFSET, j["ta_end"] + OFFSET
        out.append(umd_line("measure-gpu-completion", j["pid"], j["cmp"],
                            u64(seq) + [0x1000, 0, j["fence"], kind, status] +
                            u64(j["sub"]) + u64(j["cmp"]) + u64(HZ)))
        out.append(umd_line("measure-gpu-stages", j["pid"], j["cmp"],
                            u64(seq) + u64(start) + u64(end) + u64(ta_s) + u64(ta_e)))
        if not status and not j["compute"]:
            p = j["prelude"]
            out.append(umd_line("measure-gpu-prelude", j["pid"], j["cmp"],
                                u64(seq) + u64(p[0] + OFFSET) + u64(p[1] + OFFSET)))
            out.append(umd_line("measure-gpu-tvb", j["pid"], j["cmp"], u64(seq) + [0, 0]))
    for p in presents:
        out.append(umd_line("measure-d3d12-present", APP, p, [0] * 9))
    return out


def jobdone(j):
    qpc = [0] * len(schema.PHASES)
    qpc[PHASE["Submit"]] = j["sub"]
    qpc[PHASE["BackendBefore"]] = j["before"]
    qpc[PHASE["BackendAfter"]] = j["after"]
    qpc[PHASE["Complete"]] = j["cmp"]
    qpc[PHASE["Notify"]] = j["cmp"] + 10
    f = {c: 0 for c in schema.flat_columns(schema.JOB_DONE)}
    f.update(Fence=j["fence"], ProcessId=j["pid"], QpcFrequency=HZ,
             Completion=1 if j["failed"] else 0, IsrQpc=j["isr"], DpcQpc=j["dpc"],
             JobInfo=(schema.JOB_INFO_COMPUTE if j["compute"] else 0) |
                     (schema.JOB_INFO_UMD_BATCH if j["umd"] else 0))
    for i, v in enumerate(qpc):
        f["Qpc[%d]" % i] = v
    # the slot keeps the firmware stamps of a dropped job too (the KMD's
    # completion record does not): the decoder must drop them
    if True:
        if j["compute"]:
            f.update(FwBlockStart=j["start_q"] + OFFSET, FwBlockEnd=j["end_q"] + OFFSET,
                     FirmwareStamps=2 | 4)
        else:
            f.update(FwStamp3dStart=j["ta_end"] + OFFSET, FwStamp3dEnd=j["end_q"] + OFFSET,
                     FwTaStart=j["start_q"] + OFFSET, FwTaEnd=j["ta_end"] + OFFSET,
                     FwBlockStart=j["prelude"][0] + OFFSET, FwBlockEnd=j["prelude"][1] + OFFSET,
                     FirmwareStamps=1 | 2, FirmwareValid=3)
    return f


def dump(jobs, presents, edit=None):
    out = ["AGX_ETL_DUMP 1\n"]
    executions = 0
    for j in jobs:
        f = jobdone(j)
        if edit:
            f = edit(f)
            if f is None:
                continue
        out.append("EVENT {%s} JobDone pid=%d %s\n" % (
            schema.KMD_PROVIDER_GUID, 4 if j["pid"] == DWM else 9999,
            " ".join("%s=%d" % kv for kv in f.items())))
    for n, p in enumerate(presents):
        executions += 2
        out.append("EVENT {%s} FrameMark pid=%d Kind=1 Execution=%d Present=%d Qpc=%d\n" % (
            schema.UMD_PROVIDER_GUID, APP, executions, n, p - MS))
        out.append("EVENT {%s} FrameMark pid=%d Kind=2 Execution=%d Present=%d Qpc=%d\n" % (
            schema.UMD_PROVIDER_GUID, APP, executions, n + 1, p + 20))
    return out


class EtwFrameBudgetTests(unittest.TestCase):
    def setUp(self):
        self.jobs, self.presents = model()
        self.umd = umd_log(self.jobs, self.presents)

    def check(self, lines):
        return etw.compare(etw.read_dump(lines), self.umd)

    def test_both_decoders_agree_on_one_model(self):
        ok, report = self.check(dump(self.jobs, self.presents))
        self.assertTrue(ok, report)
        self.assertEqual(report["pid"], APP)
        self.assertGreater(report["frames"], 20)
        for column, (a, b) in report["window"].items():
            self.assertAlmostEqual(a, b, places=6, msg=column)
        self.assertGreater(report["window"]["c_work_exact_ms"][1], 0)
        self.assertGreater(report["window"]["main_3d_ms"][1], 0)

    def test_row3_columns_from_the_interrupt_stamps(self):
        frames, summary, _ = etw.analyze(etw.read_dump(dump(self.jobs, self.presents)))
        med = summary["median"]
        app_jobs = 5  # per frame; DWM jobs belong to another process
        self.assertAlmostEqual(med["irq_seen_ms"], app_jobs * 0.08, places=3)
        self.assertAlmostEqual(med["dpc_ms"], app_jobs * 0.02, places=3)
        self.assertAlmostEqual(med["wake_ms"], app_jobs * 0.06, places=3)
        # a polled completion (no interrupt stamps) is left out, not zeroed
        jobs = [dict(j, isr=0, dpc=0) if j["fence"] % 3 == 0 else j for j in self.jobs]
        frames, _, _ = etw.analyze(etw.read_dump(dump(jobs, self.presents)))
        self.assertTrue(any(f["irq_jobs"] < app_jobs for f in frames))
        self.assertTrue(all(abs(f["irq_seen_ms"] - f["irq_jobs"] * 0.08) < 1e-6 for f in frames))
        self.assertAlmostEqual(med["build_ms"], app_jobs * 0.025, places=3)
        self.assertEqual(med["irq_jobs"], app_jobs)

    def test_a_dropped_jobdone_fails(self):
        victim = self.jobs[60]["fence"]
        ok, report = self.check(dump(self.jobs, self.presents,
                                     lambda f: None if f["Fence"] == victim else f))
        self.assertFalse(ok)
        self.assertTrue(any("fences differ" in p for p in report["problems"]), report)

    def test_a_fence_mismatch_fails(self):
        victim = self.jobs[61]["fence"]

        def edit(f):
            if f["Fence"] == victim:
                f["Fence"] += 100000
            return f
        ok, report = self.check(dump(self.jobs, self.presents, edit))
        self.assertFalse(ok, report)

    def test_a_clock_offset_fails(self):
        def edit(f):
            for i in range(len(schema.PHASES)):
                if f["Qpc[%d]" % i]:
                    f["Qpc[%d]" % i] += MS // 10
            return f
        ok, report = self.check(dump(self.jobs, self.presents, edit))
        self.assertFalse(ok, report)
        self.assertTrue(any("CompleteQpc" in p for p in report["problems"]), report)

    def test_shifted_presents_fail(self):
        ok, report = self.check(dump(self.jobs, [p + 3 * MS for p in self.presents]))
        self.assertFalse(ok, report)

    def test_rows_equal_the_umd_log_rows(self):
        rows, _ = etw.umd_rows(etw.read_dump(dump(self.jobs, self.presents)))
        # present rows pair by time within 1 ms (test_shifted_presents_fail)
        norm = lambda line: (line.split()[0], line.split()[2],
                             "" if line.startswith("measure-d3d12-present") else line.split()[5]
                             ) + tuple(line.split()[6:])
        want = sorted(norm(l) for l in self.umd if not l.startswith("measure-gpu-tvb"))
        got = sorted(norm(l) for l in rows)
        # the command VA is not traced: compare it as 0 on both sides
        want = sorted(w[:5] + ("00000000",) + w[6:] if w[0] == "measure-gpu-completion" else w
                      for w in want)
        self.assertEqual(got, want)

    def test_tolerance_is_one_percent(self):
        def stretch(factor):
            def edit(f):
                if f["JobInfo"] & schema.JOB_INFO_COMPUTE and f["FwBlockEnd"]:
                    f["FwBlockStart"] = f["FwBlockEnd"] - int(
                        (f["FwBlockEnd"] - f["FwBlockStart"]) * factor)
                return f
            return edit
        ok, report = self.check(dump(self.jobs, self.presents, stretch(1.02)))
        self.assertFalse(ok)
        self.assertTrue(any("c_work_exact_ms" in p for p in report["problems"]), report)
        ok, report = self.check(dump(self.jobs, self.presents, stretch(1.003)))
        self.assertTrue(ok, report)

    def test_blits_failed_and_foreign_jobs(self):
        events = etw.read_dump(dump(self.jobs, self.presents))
        rows, _ = etw.umd_rows(events)
        completions = [r for r in rows if r.startswith("measure-gpu-completion")]
        self.assertEqual(len(completions), sum(1 for j in self.jobs if j["umd"]))
        failed = [j for j in self.jobs if j["failed"]][0]
        stages = dict((r.split()[6], r) for r in rows if r.startswith("measure-gpu-stages"))
        seq = [j["fence"] for j in self.jobs if j["umd"]].index(failed["fence"]) + 1
        self.assertTrue(stages["%08x" % seq].endswith(" ".join(["00000000"] * 8)))

    def test_cli_exit_codes(self):
        tool = ROOT / "tools" / "agx_etw_frame_budget.py"
        with tempfile.TemporaryDirectory() as tmp:
            good = pathlib.Path(tmp) / "good.txt"
            good.write_text("".join(dump(self.jobs, self.presents)))
            log = pathlib.Path(tmp) / "umd.log"
            log.write_text("".join(self.umd))
            run = lambda *a: subprocess.run([sys.executable, str(tool), *map(str, a)],
                                            capture_output=True, text=True)
            matched = run(good, "--compare", log)
            self.assertEqual(matched.returncode, 0, matched.stdout + matched.stderr)
            self.assertIn("ETW_MATCH", matched.stdout)
            cases = {
                "header": "".join(dump(self.jobs, self.presents)[1:]),
                "provider": "".join(dump(self.jobs, self.presents)).replace(
                    schema.KMD_PROVIDER_GUID, "00000000-0000-0000-0000-000000000000"),
                "missing_kmd": "".join(l for l in dump(self.jobs, self.presents)
                                       if "JobDone" not in l),
                "schema": "".join(dump(self.jobs, self.presents)).replace(" JobInfo=", " Info="),
            }
            for name, text in cases.items():
                path = pathlib.Path(tmp) / (name + ".txt")
                path.write_text(text)
                self.assertEqual(run(path).returncode, 2, name)
            bad = pathlib.Path(tmp) / "bad.txt"
            victim = self.jobs[60]["fence"]
            bad.write_text("".join(dump(self.jobs, self.presents,
                                        lambda f: None if f["Fence"] == victim else f)))
            mismatched = run(bad, "--compare", log)
            self.assertEqual(mismatched.returncode, 1)
            self.assertIn("ETW_MISMATCH", mismatched.stdout)


def snapshot_971(jobs, edit=None):
    """A v5 Wom1JobTiming971 snapshot of the last 64 jobs (KMD_SLOT_V5)."""
    import agx_gpu_frame_breakdown as bd
    slots = []
    for j in jobs[-bd.KMD_SLOTS:]:
        f = jobdone(j)
        f["Flags"], f["AheadRefusals"] = 0x4, 0
        if edit:
            edit(f)
        qpc = [f["Qpc[%d]" % i] for i in range(len(schema.PHASES))]
        sub = [f["Sub[%d]" % i] for i in range(len(schema.SUBS))]
        slots.append(bd.KMD_SLOT_V5.pack(
            f["Fence"], f["ProcessId"], f["DmaBytes"], f["DelayCount"], f["ContextToken"],
            f["TargetBytes"], *qpc, f["FwTaStart"], f["FwTaEnd"], f["FwPstate3dStart"],
            f["FwPstate3dEnd"], f["FirmwareValid"], 0, f["CpuBuild"], f["CpuComplete"],
            f["Flags"], f["AheadRefusals"], *sub, f["FwStamp3dStart"], f["FwStamp3dEnd"],
            f["FwBlockStart"], f["FwBlockEnd"], f["FirmwareStamps"], 0))
    header = bd.KMD_HEADER.pack(5, bd.KMD_HEADER.size + bd.KMD_SLOTS * bd.KMD_SLOT_V5.size,
                                len(jobs), 0, HZ, 0)
    return header + b"".join(slots)


class Compare971Tests(unittest.TestCase):
    def setUp(self):
        self.jobs, self.presents = model()
        self.events = etw.read_dump(dump(self.jobs, self.presents))

    def test_receipt_rows_equal_the_events(self):
        ok, report = etw.compare_971(self.events, snapshot_971(self.jobs))
        self.assertTrue(ok, report)
        self.assertEqual(report["matched"], 64)

    def test_a_differing_field_fails(self):
        def edit(f):
            if f["Fence"] == self.jobs[-3]["fence"]:
                f["FwBlockEnd"] += 1
        ok, report = etw.compare_971(self.events, snapshot_971(self.jobs, edit))
        self.assertFalse(ok)
        self.assertEqual(list(report["differ"].values()), [["FwBlockEnd"]])

    def test_a_missing_event_fails(self):
        victim = self.jobs[-5]["fence"]
        events = [e for e in self.events if e[3].get("Fence") != victim]
        ok, report = etw.compare_971(events, snapshot_971(self.jobs))
        self.assertFalse(ok)
        self.assertEqual(report["missing"], [victim])

    def test_late_fields_are_reported_not_judged(self):
        def edit(f):
            f["AheadRefusals"] = 7 << 16
        ok, report = etw.compare_971(self.events, snapshot_971(self.jobs, edit))
        self.assertTrue(ok, report)
        self.assertEqual(len(report["late_differ"]), 64)

    def test_unfinished_slots_are_skipped_and_too_few_fail(self):
        def edit(f):
            f["Qpc[%d]" % PHASE["Notify"]] = 0
            f["FwBlockEnd"] = 12345  # differs, but the job had not reached Notify
        ok, report = etw.compare_971(self.events, snapshot_971(self.jobs, edit))
        self.assertFalse(ok)
        self.assertEqual(report["slots"], 0)
        self.assertTrue(any("finished slots" in p for p in report["problems"]))

    def test_cli(self):
        tool = ROOT / "tools" / "agx_etw_frame_budget.py"
        with tempfile.TemporaryDirectory() as tmp:
            d = pathlib.Path(tmp) / "dump.txt"
            d.write_text("".join(dump(self.jobs, self.presents)))
            b = pathlib.Path(tmp) / "971.bin"
            b.write_bytes(snapshot_971(self.jobs))
            out = subprocess.run([sys.executable, str(tool), str(d), "--compare-971", str(b)],
                                 capture_output=True, text=True)
            self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
            self.assertIn("ETW_971_MATCH", out.stdout)
            b.write_bytes(b"\0" * 64)
            out = subprocess.run([sys.executable, str(tool), str(d), "--compare-971", str(b)],
                                 capture_output=True, text=True)
            self.assertEqual(out.returncode, 2)


class EtlDumpContractTests(unittest.TestCase):
    """The builder-side TDH reader writes what read_dump expects."""

    def test_dumper_guids_and_format(self):
        import re
        import uuid
        src = (ROOT / "tools" / "agx_etl_dump" / "agx_etl_dump.c").read_text()
        for var, text in (("AgxKmdProvider", schema.KMD_PROVIDER_GUID),
                          ("AgxUmdProvider", schema.UMD_PROVIDER_GUID)):
            body = re.search(var + r" = \{([^;]*)\};", src).group(1)
            values = [int(v, 16) for v in re.findall(r"0x[0-9a-f]+", body)]
            g = uuid.UUID(text)
            self.assertEqual(values, [g.fields[0], g.fields[1], g.fields[2]] + list(g.bytes[8:]), var)
        self.assertIn('fprintf(Out, "AGX_ETL_DUMP 1\\n");', src)
        self.assertIn('"EVENT {%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x} %ls pid=%lu"', src)
        self.assertIn('" %ls[%lu]=%llu"', src)
        self.assertIn('" %ls=%llu"', src)
        # the decoder lower-cases and strips the braces of what %08lx prints
        line = "EVENT {%s} FrameMark pid=7 Kind=2 Execution=1 Present=1 Qpc=5" % schema.UMD_PROVIDER_GUID
        with self.assertRaises(etw.DumpError):  # no KMD events: refused
            etw.read_dump(["AGX_ETL_DUMP 1", line])


if __name__ == "__main__":
    unittest.main()
