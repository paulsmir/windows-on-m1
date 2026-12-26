"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
TABLE-FEED (architect decision 2026-12-06, the B-E receipt arm): the B-E per-draw gate can prove a compute batch that
writes through a descriptor-heap table only when the heap walk feeds those accesses into Cross.Compute. That feed used
to exist only with the OV2 cross-lead feature. APPLE_AGX_D3D12_TABLE_FEED=1 (with the receipt environment) turns the
feed on alone, held constant in every arm of the receipt kit, so the arms' one variable stays
APPLE_AGX_D3D12_EXPAND_BEFORE. The feed must be OBSERVATION ONLY:
  1. the walk's sink only records: every use of `table` in SetStageHeapWalk is `if (table) Job*Range(table, ...)`, so
     the walk's bindings and return value do not depend on it (the command stream is the same with the feed on or off);
  2. the feed needs its own environment word AND the receipt environment; the N4c-v4 vertex-buffer layout rule
     stays on the cross-lead feature (AgxD3d12OwnerJobTablePlacement), so no same-execution range changes;
  3. Cross.Compute is read only by the OV2 cross shadow verdict (applied only inside the OV2-feature branch of
     owner_batch_kind) and the B-E gate: a new reader of it fails this test;
  4. the same-execution sets and verdicts are identical with and without table ranges (C harness, as N4c-v3).
A planted mutation of each rule must fail its checker.
"""
import re
import unittest
from pathlib import Path

from test_ov2_n4c_v3_placement import SAME_EXECUTION
from test_ov2_no_hazard_lead import build_run

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
HEADER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.h'
DDI = D3D12 / 'agx_d3d12_ddi.cpp'
JOB = D3D12 / 'agx_d3d12_job_barriers.h'


def body(text, start):
    s = text[text.index(start):]
    return s[:s.index('\n}\n') + 2]


def check_owner(owner):
    """TABLE-FEED predicates in the owner; returns the broken rules"""
    bad = []
    try:
        env = body(owner, 'static BOOL owner_table_feed_env(void) {')
        feed = body(owner, 'extern "C" BOOL AgxD3d12OwnerJobTableFeed(void) {')
        sink = body(owner, 'extern "C" BOOL AgxD3d12OwnerJobTableSink(void) {')
        place = body(owner, 'extern "C" BOOL AgxD3d12OwnerJobTablePlacement(void) {')
    except ValueError:
        return ['predicate missing']
    if 'GetEnvironmentVariableA("APPLE_AGX_D3D12_TABLE_FEED", value, sizeof(value)) == 1 && value[0] == \'1\'' not in env:
        bad.append('feed word')
    if 'return owner_table_feed_env() && owner_job_receipt_enabled() ? TRUE : FALSE;' not in feed:
        bad.append('feed needs the receipt environment')
    if 'return AgxD3d12OwnerJobTablePlacement() || AgxD3d12OwnerJobTableFeed() || AgxWin32Ov5Feature ? TRUE : FALSE;' not in sink:
        bad.append('sink')
    if 'return AgxWin32Ov2CrossFeature && AgxD3d12OwnerJobBarriersEnabled() ? TRUE : FALSE;' not in place:
        bad.append('placement changed')
    return bad


def check_ddi(ddi):
    """the walk's sink records only; the sinks take TableSink; the VB layout rule keeps the cross-lead predicate"""
    bad = []
    walk = body(ddi, 'static HRESULT SetStageHeapWalk(AGX_D3D12_OWNER *owner, unsigned stage, const AgxD3d12Dispatch *b, '
                     'AgxD3d12HeapScratch **scratch,\n                                bool *minmax, JobRangeSink table) {')
    uses = [l.strip() for l in walk.splitlines()[2:] if re.search(r'\btable\b', l)]
    if len(uses) != 3 or not all(re.match(r'if \(table\) Job(Descriptor|Heap)Range\(table, [^;]*\);$', u) for u in uses):
        bad.append('walk sink not observation only: %r' % uses)
    dispatch = body(ddi, 'static __declspec(noinline) HRESULT ReplayDispatch(')
    draw = body(ddi, 'static __declspec(noinline) HRESULT ReplayDraw(')
    if 'const JobRangeSink table = job && AgxD3d12OwnerJobTableSink() ? AgxD3d12OwnerJobDispatchTableRange : nullptr;' \
            not in dispatch:
        bad.append('dispatch sink')
    if 'const JobRangeSink table = job && AgxD3d12OwnerJobTableSink() ? AgxD3d12OwnerJobDrawTableRange : nullptr;' \
            not in draw:
        bad.append('draw sink')
    ranges = body(ddi, 'static void JobDrawRanges(')
    if 'const unsigned cross = AgxD3d12OwnerJobTablePlacement() ? 1u : 0u;' not in ranges or 'TableFeed' in ranges \
            or 'TableSink' in ranges:
        bad.append('VB layout rule must stay on the cross-lead feature')
    return bad


def check_readers(job, owner):
    """Cross.Compute readers: the cross shadow verdict, its fold verdict and the B-E gate only; the shadow verdict is applied inside the
    OV2-feature branch only"""
    bad = []
    readers = set()
    for m in re.finditer(r'static inline [^{;]*?\b(AgxD3d12Job\w+)\s*\([^)]*\)\s*\{', job):
        start = m.end()
        end = job.index('\n}\n', start)
        b = job[start:end].replace('AgxD3d12JobRangeClear(&j->Cross.Compute)', '') \
                          .replace('AgxD3d12JobRangeMerge(&j->Cross.Compute,', '')
        if re.search(r'Cross\.Compute\b', b):
            readers.add(m.group(1))
    if readers != {'AgxD3d12JobCrossBarrier', 'AgxD3d12JobCrossFold', 'AgxD3d12JobExpandBeforeRefusal'}:
        bad.append('Cross.Compute readers %s' % sorted(readers))
    kind = body(owner, 'static unsigned owner_batch_kind(unsigned kind) {')
    gate = kind.index('if (kind == 2u && (AgxWin32Ov2Feature || AgxWin32Ov2CrossFeature)) {')
    apply = kind.find('independent = AgxD3d12JobCrossApply(')
    sets = [m.start() for m in re.finditer(r'\bindependent = ', kind)]
    if apply < gate or any(s < gate for s in sets[1:]):
        bad.append('a verdict assignment outside the OV2-feature branch')
    return bad


class TableFeed(unittest.TestCase):
    def setUp(self):
        self.owner, self.ddi, self.job = OWNER.read_text(), DDI.read_text(), JOB.read_text()

    def test_owner_predicates(self):
        self.assertEqual(check_owner(self.owner), [])
        self.assertIn('BOOL AgxD3d12OwnerJobTableFeed(void);', HEADER.read_text())
        self.assertIn('BOOL AgxD3d12OwnerJobTableSink(void);', HEADER.read_text())

    def test_ddi_sink_is_observation_only(self):
        self.assertEqual(check_ddi(self.ddi), [])

    def test_cross_compute_readers(self):
        self.assertEqual(check_readers(self.job, self.owner), [])

    def test_same_execution_identical_with_tables(self):
        r = build_run(SAME_EXECUTION, [], [D3D12])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.split(), ['same'])

    def test_planted_mutations_fail(self):
        o, d, j = self.owner, self.ddi, self.job
        planted = {
            'feed without receipt env': check_owner(o.replace(
                'return owner_table_feed_env() && owner_job_receipt_enabled() ? TRUE : FALSE;',
                'return owner_table_feed_env() ? TRUE : FALSE;')),
            'feed in placement': check_owner(o.replace(
                'return AgxWin32Ov2CrossFeature && AgxD3d12OwnerJobBarriersEnabled() ? TRUE : FALSE;',
                'return (AgxWin32Ov2CrossFeature || AgxD3d12OwnerJobTableFeed()) && AgxD3d12OwnerJobBarriersEnabled()'
                ' ? TRUE : FALSE;')),
            'walk binds through the sink': check_ddi(d.replace(
                'if (table) JobDescriptorRange(table, view, job_stage | AGX_D3D12_JOB_SRC_VIEW);',
                'if (table) JobDescriptorRange(table, view, job_stage | AGX_D3D12_JOB_SRC_VIEW);\n'
                '        if (table && !view->heap) return E_FAIL;')),
            'VB rule follows the feed': check_ddi(d.replace(
                'const unsigned cross = AgxD3d12OwnerJobTablePlacement() ? 1u : 0u;',
                'const unsigned cross = AgxD3d12OwnerJobTableSink() ? 1u : 0u;')),
            'dispatch sink on placement only': check_ddi(d.replace(
                'job && AgxD3d12OwnerJobTableSink() ? AgxD3d12OwnerJobDispatchTableRange',
                'job && AgxD3d12OwnerJobTablePlacement() ? AgxD3d12OwnerJobDispatchTableRange')),
            'new Cross.Compute reader': check_readers(j.replace(
                'static inline unsigned AgxD3d12JobBarrierIndependent(const AGX_D3D12_JOB_BARRIERS *j) {\n'
                '  return AgxD3d12JobBarrierRefusal(j) == 0u ? 1u : 0u;',
                'static inline unsigned AgxD3d12JobBarrierIndependent(const AGX_D3D12_JOB_BARRIERS *j) {\n'
                '  return AgxD3d12JobBarrierRefusal(j) == 0u && !j->Cross.Compute.Count ? 1u : 0u;'), o),
            'shadow applied outside the OV2 branch': check_readers(j, o.replace(
                '  if (kind == 2u && (AgxWin32Ov2Feature || AgxWin32Ov2CrossFeature)) {',
                '  if (kind == 2u) independent = AgxD3d12JobCrossApply(1u, 1u, 0u, 0u);\n'
                '  if (kind == 2u && (AgxWin32Ov2Feature || AgxWin32Ov2CrossFeature)) {')),
        }
        for name, bad in planted.items():
            self.assertNotEqual(bad, [], name)
        # the C harness's planted twin: a table range leaking into a same-execution set must be seen
        leak = SAME_EXECUTION.replace('if (tables) AgxD3d12JobCrossTableRange(&j, 1, &T, 0, 256, 1u | VIEW);',
                                      'if (tables) { AgxD3d12JobCrossTableRange(&j, 1, &T, 0, 256, 1u | VIEW); '
                                      'AgxD3d12JobBarrierDispatchRange(&j, &T, 0, 256, 1u | VIEW); }', 1)
        self.assertNotEqual(leak, SAME_EXECUTION)
        r = build_run(leak, [], [D3D12])
        self.assertNotEqual(r.stdout.split(), ['same'], r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
