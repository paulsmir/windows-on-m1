"""T8 E4 (EXP3179 R5): the exact dispatch -> KMD job join and its fail-closed rules.

Real bugs these invariants catch:
- the QPC-window join of EXP3179 (a dispatch's job is submitted by VidSch
  ~0.26 ms after the dispatch event, in pairs, so 97 % of the split run's
  dispatches came out as no_job / several_jobs): with Submit events every
  dispatch must map to its own job exactly;
- a join that silently shifts after a lost or extra JobDone, a lost or
  repeated UMD Submit event, a repeated fence, a KMD Submit stamp before the
  UMD call, dispatches spread over two contexts, or a kind pattern too poor
  to tell offsets apart: each must print JOIN_FAIL_CLOSED, never a table;
- a lost JobDone after the last render pair (kind cannot show it): no
  dispatch past the last matched render pair may be joined.

The model has run C's shape (EXP3179 dumpC): split=all, ~11 % before-split
extra compute flushes, ~2 % render jobs, touches, VidSch lag longer than
the dispatch spacing, a KMD head the UMD session missed and a UMD tail the
KMD session missed. AGX_K1_DUMPC=<dumpC.txt.gz> also replays the real KMD
stream of EXP3179 run C with planted drops and repeats (opt-in: ~1 min).
"""
import contextlib
import io
import os
import pathlib
import random
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_etw_frame_budget as etw  # noqa: E402
import agx_etw_schema as schema  # noqa: E402

KMD, UMD = schema.KMD_PROVIDER_GUID, schema.UMD_PROVIDER_GUID
HZ = 24_000_000
US = HZ // 1_000_000
PID, CTX, TOKEN = 7288, 0x1234, 999
SUBMIT, COMPLETE = etw.PHASE['Submit'], etw.PHASE['Complete']


def jobdone(fence, compute, submit, gpu_ticks, token=TOKEN, pid=PID):
    f = {c: 0 for c in schema.flat_columns(schema.JOB_DONE)}
    f.update(Fence=fence, ProcessId=pid, ContextToken=token, QpcFrequency=HZ,
             JobInfo=schema.JOB_INFO_UMD_BATCH | (schema.JOB_INFO_COMPUTE if compute else 0),
             FirmwareStamps=etw.FW_STAMP_BLOCK | etw.FW_STAMP_3D, FwBlockStart=1000,
             FwBlockEnd=1000 + gpu_ticks)
    f['Qpc[%d]' % SUBMIT] = submit
    f['Qpc[%d]' % COMPLETE] = submit + 500 * US
    return (KMD, schema.JOB_DONE_EVENT, 4, f)


def model(frames=60, seed=7, head=40, tail=30):
    """Events of a split=all run, plus truth {dispatch Sequence: own fence}."""
    rng = random.Random(seed)
    t, seq, dseq, fence, kmd_t = 10 * HZ, 500, 0, 5000, 0
    umd, kmd, truth, presents = [], [], {}, []

    def submit(kind, recorded, gpu_ticks=0):
        nonlocal t, seq, fence, kmd_t
        seq += 1
        s = dict(Sequence=seq, Context=CTX, Kind=kind, Status=0, CommandBytes=72, PrivateBytes=24,
                 Recorded=recorded, Qpc=t)
        umd.append((UMD, schema.SUBMIT_EVENT, PID, s))
        t += rng.randint(4, 30) * US
        if kind == schema.SUBMIT_KIND_TOUCH:
            return None
        fence += 1
        kmd_t = max(kmd_t + 4 * US, s['Qpc'] + rng.randint(127, 650) * US)  # VidSch lag, pairs
        kmd.append(jobdone(fence, kind == schema.SUBMIT_KIND_COMPUTE, kmd_t, gpu_ticks or rng.randint(1, 9)))
        return fence

    for _ in range(frames):
        presents.append(t)
        umd.append((UMD, schema.FRAME_MARK_EVENT, PID, dict(Kind=schema.FRAME_KIND_PRESENT, Execution=0,
                                                            Present=len(presents), Qpc=t)))
        t += 50 * US
        for k in range(12):
            if k in (0, 6):
                submit(schema.SUBMIT_KIND_RENDER, dseq)
            if rng.random() < 0.11:
                submit(schema.SUBMIT_KIND_COMPUTE, dseq)  # before-split flush of pending compute
            if rng.random() < 0.02:
                submit(schema.SUBMIT_KIND_TOUCH, dseq)
            dseq += 1
            umd.append((UMD, schema.DISPATCH_EVENT, PID, dict(
                Sequence=dseq, ShaderHash=0x1000 + k, GroupsX=64, GroupsY=64, GroupsZ=1, ThreadsX=8,
                ThreadsY=8, ThreadsZ=1, Indirect=0, IndirectOffset=0, Split=schema.SPLIT_ALL, Qpc=t)))
            t += rng.randint(40, 300) * US
            truth[dseq] = submit(schema.SUBMIT_KIND_COMPUTE, dseq, gpu_ticks=dseq * 10)
    # the KMD session starts first (a head the UMD missed) and stops first (a UMD tail)
    first_umd = next(i for i, e in enumerate(umd) if e[1] == schema.SUBMIT_EVENT)
    head_jobs = [jobdone(4000 + i, i % 7 == 3, umd[first_umd][3]['Qpc'] - (head - i) * 200 * US, 5)
                 for i in range(head)]
    kmd = head_jobs + kmd
    kmd_tail = kmd[len(kmd) - tail:]
    kmd = kmd[:len(kmd) - tail]
    lost = {e[3]['Fence'] for e in kmd_tail}
    truth = {d: f for d, f in truth.items() if f not in lost}
    return umd, kmd, truth


def events_of(umd, kmd):
    return kmd + umd


class SubmitJoinTests(unittest.TestCase):
    def setUp(self):
        self.umd, self.kmd, self.truth = model()

    def join(self, umd=None, kmd=None):
        return etw.submit_join(events_of(self.umd if umd is None else umd,
                                         self.kmd if kmd is None else kmd), PID)

    def fails(self, reason, umd=None, kmd=None):
        with self.assertRaises(etw.JoinFailClosed) as ctx:
            self.join(umd, kmd)
        self.assertTrue(str(ctx.exception).startswith(reason), str(ctx.exception))

    def test_every_bracketed_dispatch_maps_to_its_own_job(self):
        joined, umd_qpc, report = self.join()
        self.assertGreater(len(joined), 600)
        for d, job in joined.items():
            self.assertEqual(job['Fence'], self.truth[d], d)
        missing = set(self.truth) - set(joined)
        self.assertEqual(len(missing), report['unbracketed'])
        self.assertLess(len(missing), 20)  # only the ends: before the first / after the last render pair
        ctx = report['contexts'][CTX]
        self.assertEqual((ctx['kmd_context'], ctx['kmd_head'], ctx['failed']), (TOKEN, 40, 0))
        self.assertGreater(ctx['touches'], 0)

    def test_dispatch_table_times_each_dispatch_with_its_job(self):
        rows, summary = etw.dispatch_table(events_of(self.umd, self.kmd), skip=0.0)
        self.assertEqual(summary['join'], 'submit')
        timed = [r for r in rows if r['gpu_ms'] is not None]
        self.assertEqual(len(timed), len(self.join()[0]))
        for r in timed:
            self.assertAlmostEqual(r['gpu_ms'], r['sequence'] * 10 * 1e3 / HZ)
        self.assertNotIn('no_job', summary['untimed'])
        self.assertNotIn('several_jobs', summary['untimed'])

    def test_old_dumps_keep_the_window_join(self):
        umd = [e for e in self.umd if e[1] != schema.SUBMIT_EVENT]
        _, summary = etw.dispatch_table(events_of(umd, self.kmd), skip=0.0)
        self.assertEqual(summary['join'], 'qpc_window')

    def test_a_lost_jobdone_fails_closed(self):
        self.assertGreater(len(self.kmd), 900)
        for at in (100, 300, 500, 800):
            kmd = self.kmd[:at] + self.kmd[at + 1:]
            self.fails('context_alignment', kmd=kmd)

    def test_an_extra_jobdone_fails_closed(self):
        prev = self.kmd[700][3]
        extra = jobdone(0, True, prev['Qpc[%d]' % SUBMIT], 3)  # a job no UMD submit made
        kmd = [(a, b, c, dict(f)) for a, b, c, f in self.kmd[:701] + [extra] + self.kmd[701:]]
        for i, e in enumerate(kmd):  # fences stay increasing through the planted one
            e[3]['Fence'] = 4000 + i
        self.fails('context_alignment', kmd=kmd)

    def test_a_repeated_jobdone_fails_closed(self):
        self.fails('kmd_duplicate_fence', kmd=self.kmd[:900] + [self.kmd[899]] + self.kmd[900:])

    def test_a_lost_or_repeated_submit_event_fails_closed(self):
        subs = [i for i, e in enumerate(self.umd) if e[1] == schema.SUBMIT_EVENT]
        at = subs[len(subs) // 2]
        self.fails('umd_sequence_gap', umd=self.umd[:at] + self.umd[at + 1:])
        self.fails('umd_sequence_gap', umd=self.umd[:at] + [self.umd[at]] + self.umd[at:])

    def test_a_kmd_stamp_before_the_umd_call_fails_closed(self):
        kmd = [(a, b, c, dict(f)) for a, b, c, f in self.kmd]
        sub = [i for i, e in enumerate(self.umd) if e[1] == schema.SUBMIT_EVENT]
        # the 600th paired job: stamp it before its UMD call (and keep the stream ordered)
        j = 40 + 600
        u = [self.umd[i][3] for i in sub if self.umd[i][3]['Kind'] != schema.SUBMIT_KIND_TOUCH][600]
        kmd[j][3]['Qpc[%d]' % SUBMIT] = u['Qpc'] - 1
        for i in range(j - 1, -1, -1):
            kmd[i][3]['Qpc[%d]' % SUBMIT] = min(kmd[i][3]['Qpc[%d]' % SUBMIT], kmd[i + 1][3]['Qpc[%d]' % SUBMIT])
        self.fails('context_alignment', kmd=kmd)

    def test_a_dispatch_owned_by_a_render_submit_fails_closed(self):
        umd = [(a, b, c, dict(f)) for a, b, c, f in self.umd]
        kmd = [(a, b, c, dict(f)) for a, b, c, f in self.kmd]
        target = sorted(self.truth)[300]
        own = next(e for e in umd if e[1] == schema.SUBMIT_EVENT and e[3]['Recorded'] == target)
        own[3]['Kind'] = schema.SUBMIT_KIND_RENDER
        job = next(e for e in kmd if e[3]['Fence'] == self.truth[target])
        job[3]['JobInfo'] = schema.JOB_INFO_UMD_BATCH
        self.fails('dispatch_submit_not_compute', umd=umd, kmd=kmd)

    def test_dispatches_in_two_contexts_fail_closed(self):
        umd = [(a, b, c, dict(f)) for a, b, c, f in self.umd]
        kmd = [(a, b, c, dict(f)) for a, b, c, f in self.kmd]
        # move the second half of the run to a second context pair (own sequences)
        subs = [e for e in umd if e[1] == schema.SUBMIT_EVENT]
        half = len(subs) // 2
        moved = set()
        for n, e in enumerate(subs[half:]):
            e[3]['Context'], e[3]['Sequence'] = 0x5678, n + 1
            moved.add(e[3]['Qpc'])
        firsts = [e for e in umd if e[1] == schema.SUBMIT_EVENT and e[3]['Context'] == CTX and
                  e[3]['Kind'] != schema.SUBMIT_KIND_TOUCH]
        pairs = len(firsts)
        for i, e in enumerate(kmd[40:]):
            if i >= pairs:
                e[3]['ContextToken'] = 1001
        self.fails('dispatches_span_contexts', umd=umd, kmd=kmd)

    def test_too_few_render_pairs_fail_closed(self):
        umd, kmd, _ = model(frames=3, head=0, tail=0)
        with self.assertRaises(etw.JoinFailClosed) as ctx:
            etw.submit_join(events_of(umd, kmd), PID)
        self.assertRegex(str(ctx.exception), r'^(alignment_not_decisive|ambiguous_offset) ')

    def test_a_loss_after_the_last_render_pair_joins_nothing_wrong(self):
        renders = [i for i, e in enumerate(self.kmd) if not e[3]['JobInfo'] & schema.JOB_INFO_COMPUTE]
        at = renders[-1] + 3
        kmd = self.kmd[:at] + self.kmd[at + 1:]
        joined, _, _ = self.join(kmd=kmd)
        for d, job in joined.items():
            self.assertEqual(job['Fence'], self.truth[d], d)

    def test_cli_prints_join_ok_and_join_fail_closed(self):
        def text(events):
            lines = ['AGX_ETL_DUMP 1']
            for prov, name, pid, f in events:
                lines.append('EVENT {%s} %s pid=%d %s' % (prov, name, pid,
                                                          ' '.join('%s=%d' % kv for kv in f.items())))
            return '\n'.join(lines) + '\n'

        def run(events, *args):
            with tempfile.TemporaryDirectory() as tmp:
                path = pathlib.Path(tmp) / 'd.txt'
                path.write_text(text(events))
                out = io.StringIO()
                argv = sys.argv
                sys.argv = ['agx_etw_frame_budget.py', str(path)] + list(args)
                try:
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
                        code = etw.main()
                finally:
                    sys.argv = argv
            return code, out.getvalue()

        code, out = run(events_of(self.umd, self.kmd), '--join-check')
        self.assertEqual(code, 0, out)
        self.assertIn('JOIN_OK pid=%d' % PID, out)
        bad = self.kmd[:500] + self.kmd[501:]
        code, out = run(events_of(self.umd, bad), '--join-check')
        self.assertEqual(code, 3)
        self.assertIn('JOIN_FAIL_CLOSED context_alignment', out)
        with tempfile.TemporaryDirectory() as tmp:
            code, out = run(events_of(self.umd, bad), '--dispatches', str(pathlib.Path(tmp) / 'x.csv'))
        self.assertEqual(code, 3)
        self.assertIn('JOIN_FAIL_CLOSED', out)


@unittest.skipUnless(os.environ.get('AGX_K1_DUMPC'), 'AGX_K1_DUMPC=<EXP3179 dumpC.txt.gz> (opt-in, ~1 min)')
class RealDumpReplayTests(unittest.TestCase):
    """EXP3179 run C's real KMD stream (526,636 compute + 11,234 render UMD-batch
    jobs of the GravityMark process), with a UMD Submit stream synthesized from it:
    the kind pattern of the real run must give one offset, and planted losses and
    repeats anywhere between render pairs must fail closed."""

    @classmethod
    def setUpClass(cls):
        with etw.open_dump(os.environ['AGX_K1_DUMPC']) as handle:
            events = etw.read_dump(handle)
        pid = max((p for _, n, p, _ in events if n == schema.DISPATCH_EVENT),
                  key=[p for _, n, p, _ in events if n == schema.DISPATCH_EVENT].count)
        js = sorted((e for e in events if e[1] == schema.JOB_DONE_EVENT and e[3]['ProcessId'] == pid and
                     e[3]['JobInfo'] & schema.JOB_INFO_UMD_BATCH), key=lambda e: e[3]['Fence'])
        token = js[0][3]['ContextToken']
        cls.pid, cls.kmd = pid, [e for e in js if e[3]['ContextToken'] == token]
        cls.head = 25
        umd, last = [], 0
        for n, e in enumerate(cls.kmd[cls.head:]):
            f = e[3]
            q = max(last + 1, f['Qpc[%d]' % SUBMIT] - 120 * US)
            last = q
            umd.append((UMD, schema.SUBMIT_EVENT, pid, dict(
                Sequence=n + 1, Context=CTX, Kind=1 if f['JobInfo'] & schema.JOB_INFO_COMPUTE else 0,
                Status=0, CommandBytes=72, PrivateBytes=24, Recorded=0, Qpc=q)))
        cls.umd = umd

    def join(self, kmd):
        return etw.submit_join(self.kmd[:0] + kmd + self.umd, self.pid)

    def test_real_kind_pattern_gives_one_offset(self):
        _, _, report = self.join(self.kmd)
        ctx = report['contexts'][CTX]
        self.assertEqual(ctx['kmd_head'], self.head)
        self.assertEqual(ctx['pairs'], len(self.kmd) - self.head)
        self.assertGreater(ctx['render_pairs'], 10000)

    def test_planted_losses_and_repeats_fail_closed(self):
        renders = [i for i, e in enumerate(self.kmd) if not e[3]['JobInfo'] & schema.JOB_INFO_COMPUTE]
        lo, hi = renders[1], renders[-1]
        rng = random.Random(3179)
        for at in sorted(rng.sample(range(lo + 1, hi), 12)):
            with self.subTest(lost=at), self.assertRaises(etw.JoinFailClosed):
                self.join(self.kmd[:at] + self.kmd[at + 1:])
        for at in sorted(rng.sample(range(lo + 1, hi), 4)):
            with self.subTest(repeated=at), self.assertRaises(etw.JoinFailClosed):
                self.join(self.kmd[:at] + [self.kmd[at]] + self.kmd[at:])


if __name__ == '__main__':
    unittest.main()
