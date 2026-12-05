"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-ROW per block (gap review 2026-12-05; default ON since EXP3104 KIT-ROWB KEEP, APPLE_AGX_SCHED_ROW_BLOCK=0 exactly kills it;
mesa/scripts/native-asahi-latency-schedule.py): the promoted C-ROW judges the whole function, so one block whose row
rewrite costs a register or an instruction refuses the rewrite of every other block (traversal 97ae4b027aa43c6c:
registers 79 -> 87; bdb1944a: 8 instructions). With the switch the refused rewrite is tried one block at a time under
the same clauses and the blocks that break one stay as scheduled. This test fails if:
- with the kill switch "0" one of the 82 GravityMark compute compiles differs from the 3047 compile, or with any other
  value ("1", "2", "11", "on") from the default compile;
- by default (on) a kernel loses threads, gains half-registers, spills, fills, scratch, instructions, code bytes
  or raw waits, changes its number of device loads, or has MORE load issue runs than without it;
- the traversal kernel and bdb1944a do not lose issue runs by default (the defect itself), or a kernel whose
  whole-function C-ROW compile is already kept (k48, k49, de951f8f) changes at all;
- by default a kernel has more issue runs than with the C-ROW kill switch;
- the rule text loses a clause, the mask is not cleared before a whole-function compile, or the switch reader
  turns the search off for anything but exactly "0".
NOT covered here: that fewer issue runs are faster on hardware (run rule, section 64 of the gap review note); the
guest compile against this fixture compile; MSVC.
"""
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py'
TRAVERSAL, C4 = '97ae4b027aa43c6c', '806ee7b1bdb1944a'
KEPT_WHOLE = ('a8260e4297efffb3', '6cf11e8ab1db88bf', 'de951f8f520e6881')
LINE = re.compile(r'\s*[0-9a-f]+:\s+[0-9a-f]+\s+(\S+)')


def issue_runs(stdout):
    """(device loads, maximal runs of adjacent device loads, raw waits) of the selected main function."""
    main = stdout[stdout.index('SELECTED MAIN BEGIN'):stdout.index('SELECTED MAIN END')]
    loads = runs = waits = 0
    previous = False
    for line in main.splitlines():
        m = LINE.match(line)
        if not m:
            continue
        is_load = m.group(1) == 'load'
        loads += is_load
        runs += is_load and not previous
        waits += m.group(1) == 'wait'
        previous = is_load
    return loads, runs, waits


class RowBlockRule(unittest.TestCase):
    def test_rule_text(self):
        text = SCRIPT.read_text()
        self.assertIn('const char *env = getenv("APPLE_AGX_SCHED_ROW_BLOCK");\n      on = !(env && env[0] == \'0\' && !env[1]);',
                      text)
        # the whole-function compile never reads a mask
        self.assertIn('      agx_win32_row_skip_next = NULL;\n      unsigned ordered = agx_compile_function_nir(', text)
        rule = text[text.index('/* C-ROW per block (APPLE_AGX_SCHED_ROW_BLOCK=1): the whole-function'):]
        rule = rule[:rule.index('/* promoted C-ROW alone: RC122 packs')]
        self.assertIn('if (!keep && blocks && changed && order_bits == AGX_WIN32_SCHED_ROW && '
                      'agx_win32_sched_row_block_selected() &&\n          agx_win32_fn_row_seq <= AGX_WIN32_ROW_VISITS) {',
                      rule)
        clauses = ('agx_win32_latency_keeps(out, &chosen)', 'out->stats.gprs <= chosen.stats.gprs',
                   'out->stats.instrs <= chosen.stats.instrs')
        for clause in clauses:
            self.assertEqual(rule.count(clause), 2, clause)  # per block and for the result
        self.assertIn('agx_win32_fn_waits <= chosen_waits', rule)
        self.assertIn('order_waits <= chosen_waits', rule)
        self.assertIn('keep = taken && blocks && changed &&', rule)
        self.assertIn('if (!keep)\n            agx_win32_row_skip_next = NULL;', rule)
        # scheduler: a masked visit is not rewritten; only visits below the limit can be masked or recorded
        self.assertIn('const bool masked = visit < AGX_WIN32_ROW_VISITS && ctx->windows_row_skip &&', text)
        self.assertIn('if (!masked && agx_win32_row_order(order, nr_ins, memctx) && visit < AGX_WIN32_ROW_VISITS)', text)
        self.assertIn('#define AGX_WIN32_ROW_VISITS 256u', text)
        self.assertIn('uint32_t windows_row_done[8];', text)


class RowBlockCompile(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='sched-row-block-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'sched_row_block_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            raise unittest.SkipTest('GravityMark captures or root views missing')
        with open(ROOT_VIEWS) as f:
            cls.rv = json.load(f)['root_views']
        cls.cache = {}

    def compile(self, h, block=None, row=None):
        key = (h, block, row)
        if key not in self.cache:
            name = f'{h}-s5-r0.bin'
            r = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                                f'--root-views={self.rv[name]}', '--print-selected', f'--tag={h[8:]}'],
                               env=clean_env(APPLE_AGX_SCHED_ROW=row, APPLE_AGX_SCHED_ROW_BLOCK=block),
                               capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stderr[-400:])
            cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
            f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
            loads, runs, waits = issue_runs(r.stdout)
            trials = re.search(r'^ROWTRIALS (\d+)$', r.stdout, re.M)
            self.cache[key] = dict(threads=int(f('threads')), loads=loads, runs=runs, fnv=f('binary-fnv'),
                                   trials=int(trials.group(1)) if trials else 0,
                                   cost=tuple(int(f(k)) for k in ('gprs', 'spills', 'fills', 'scratch', 'instrs', 'code'))
                                   + (waits,))
        return self.cache[key]

    def kernels(self):
        return sorted(name[:16] for name in self.rv)

    def test_on_keeps_what_the_246bf8e28_walk_kept(self):
        """The search-order fix (fewer trial compiles) keeps exactly the blocks the greedy walk of 246bf8e28 kept."""
        pin = json.loads((ROOT / 'tests/data/row_block_rb_fnv.json').read_text())['rb_fnv']
        self.assertEqual(sorted(pin), self.kernels())
        for h in self.kernels():
            with self.subTest(kernel=h):
                self.assertEqual(self.compile(h)['fnv'], pin[h])

    def test_trial_compiles_bounded(self):
        """Compile cost: the walk compiled once per candidate block (70 trials over the 82 kernels, 25 for 9f0d0b9d);
        the guarded bisection needs 32 (max 8, bdb1944a), and a run of refusals costs no more than the walk (0c2c715a:
        5 candidates, all refused, 5 trials). Off compiles none."""
        on = {h: self.compile(h)['trials'] for h in self.kernels()}
        self.assertLessEqual(sum(on.values()), 40, on)
        self.assertLessEqual(max(on.values()), 12, on)
        self.assertGreater(on[C4], 0)                 # the counter is wired (bdb1944a enters the search)
        self.assertLessEqual(on['0c2c715a4575aeb8'], 5)  # all five refused: not above the walk's five
        self.assertEqual(sum(self.compile(h, '0')['trials'] for h in self.kernels()), 0)

    def test_kill_switch_is_the_3047_compile_and_other_values_the_default(self):
        off = json.loads((ROOT / 'tests/data/row_block_rb_fnv.json').read_text())['off_fnv']
        for h in self.kernels():
            with self.subTest(kernel=h):
                self.assertEqual(self.compile(h, '0')['fnv'], off[h])
            for value in ('1', '2', '11', 'on'):
                with self.subTest(kernel=h, value=value):
                    self.assertEqual(self.compile(h, value)['fnv'], self.compile(h)['fnv'])

    def test_on_never_costs_and_never_adds_runs(self):
        changed = []
        for h in self.kernels():
            with self.subTest(kernel=h):
                off, on = self.compile(h, '0'), self.compile(h)
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertEqual(on['loads'], off['loads'])
                for field, a, b in zip(('gprs', 'spills', 'fills', 'scratch', 'instrs', 'code', 'waits'), on['cost'],
                                       off['cost']):
                    self.assertLessEqual(a, b, field)
                self.assertLessEqual(on['runs'], off['runs'])
                if on['fnv'] != off['fnv']:
                    self.assertLess(on['runs'], off['runs'])
                    changed.append(h)
        self.assertIn(TRAVERSAL, changed)
        self.assertIn(C4, changed)
        for h in KEPT_WHOLE:
            self.assertNotIn(h, changed)
        # the defect: traversal 54 runs for 54 loads, bdb1944a 91 for 92
        self.assertLessEqual(self.compile(TRAVERSAL)['runs'], 37)
        self.assertEqual(self.compile(TRAVERSAL, '0')['runs'], 54)
        self.assertLessEqual(self.compile(C4)['runs'], 60)

    def test_default_never_has_more_runs_than_the_kill_switch(self):
        for h in self.kernels():
            with self.subTest(kernel=h):
                self.assertLessEqual(self.compile(h)['runs'], self.compile(h, row='0')['runs'])


if __name__ == '__main__':
    unittest.main()
