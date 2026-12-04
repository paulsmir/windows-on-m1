"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-ROW (APPLE_AGX_SCHED_ROW=1; side note K48-ORDER-SLOT-DESIGN.md section 3, EXP3082 K48SO: the row-load order carries
k48 segment M): the pinned bottom-up scheduler interleaves an independent load group with its address arithmetic
(iadd, load, iadd, load, ...), so each address computation sits between two issued loads and the allocator reuses the
address register while the previous load still reads it. SM's hand form (EXP3079 / EXP3082) computes the addresses
first and issues the loads back to back. The test fails if:
- with the switch on, k48 (a8260e42/97efffb3) keeps the row gaps of its interleaved load groups (a load preceded,
  since the previous load and without a wait, by an ALU instruction that writes one of its address registers; the
  count must fall by at least 2), or traversal / k49 gain row gaps;
- any of the 82 GravityMark compute compiles with the switch on loses threads, gains GPRs, spills / fills / scratch, gains
  a raw wait or gains reorderable rounds (the C-ORDER keep rule applies to the C-ROW variant);
- any value other than exactly "1" changes a compile, APPLE_AGX_SCHED_ROW_TAGS does not limit the switch to the named
  kernels (untagged compile, unparsable list: the off binary), or the switch changes a C-ORDER compile when absent;
- the ORDERKEEP receipt of a tagged C-ROW compile does not describe the kept result.
"""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env
from test_sched_order import LINE, CF, NOWRITE, regs, rounds


def row_gaps(main):
    """Loads preceded, since the previous load and with no wait, branch or barrier in between, by an instruction that
    writes one of their address registers (the interleaved iadd / load form)."""
    gaps = 0; since = None
    for line in main.splitlines():
        m = LINE.match(line)
        if not m:
            continue
        op = m.group(2); args = [a.strip() for a in m.group(3).split(',')]
        if op in ('wait', 'barrier') or op.startswith(CF):
            since = None; continue
        if op == 'load' and len(args) >= 6:
            if since is not None and regs(','.join(args[1:3])) & since:
                gaps += 1
            since = set(); continue
        if since is not None and args and re.match(r'^r\d', args[0]) and not op.startswith(NOWRITE):
            since |= regs(args[0])
    return gaps


class RowGapCounter(unittest.TestCase):
    def test_counts_interleaved_address_writes(self):
        main = '\n'.join([
            '0: 00 iadd r2, u0, 1',
            '8: 00 load r4, du6, r2, i32, x, a',
            '10: 00 iadd r2, u0, 2',                   # writes the next load's address: a gap
            '18: 00 load r6, du6, r2, i32, x, b',
            '20: 00 iadd r9, u0, 3',
            '28: 00 load r8, du6, r3, i32, x, a',     # its address r3 was not written in between: no gap
            '30: 00 wait a',
            '38: 00 iadd r2, u0, 4',
            '40: 00 load r1, du6, r2, i32, x, a',     # after a wait: not counted
        ])
        self.assertEqual(row_gaps(main), 1)


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class SchedRow(unittest.TestCase):
    TRAVERSAL, K49, K48 = '97ae4b027aa43c6c', '6cf11e8ab1db88bf', 'a8260e4297efffb3'

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='sched-row-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'crow_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.rv = json.load(open(ROOT_VIEWS))['root_views']
        cls.cache = {}

    def compile(self, h, row=None, tag=None, tags=None, order=None):
        key = (h, row, tag, tags, order)
        if key in self.cache:
            return self.cache[key]
        args = [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={self.rv[f"{h}-s5-r0.bin"]}',
                '--soft-fault-loads', '--print-selected']
        if tag:
            args.append(f'--tag={tag}')
        run = subprocess.run([str(self.binary), *args],
                             env=clean_env(APPLE_AGX_SCHED_ROW=row, APPLE_AGX_SCHED_ROW_TAGS=tags, APPLE_AGX_SCHED_ORDER=order),
                             capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        out = run.stdout
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        r = {'threads': int(f('threads')), 'gprs': int(f('gprs')), 'spills': int(f('spills')), 'fills': int(f('fills')),
             'scratch': int(f('scratch')), 'fnv': f('binary-fnv'), 'rounds': rounds(main), 'gaps': row_gaps(main),
             'receipt': next((l for l in out.splitlines() if l.startswith('ORDERKEEP ')), None)}
        self.cache[key] = r
        return r

    def test_only_exactly_one_enables(self):
        off = self.compile(self.K48)['fnv']
        for value in ('0', '2', ' 1', '1 ', 'true'):
            with self.subTest(value=value):
                self.assertEqual(self.compile(self.K48, value)['fnv'], off)
        self.assertNotEqual(self.compile(self.K48, '1')['fnv'], off)

    def test_k48_rows_issue_back_to_back(self):
        a, b = self.compile(self.K48), self.compile(self.K48, '1')
        self.assertLessEqual(b['gaps'], a['gaps'] - 2, (a['gaps'], b['gaps']))
        for name, h in (('traversal', self.TRAVERSAL), ('k49', self.K49)):
            with self.subTest(kernel=name):
                self.assertLessEqual(self.compile(h, '1')['gaps'], self.compile(h)['gaps'], name)

    def test_all_gm_compute_compiles_keep_rule(self):
        caps = sorted(CAPS.glob('*-s5-r0.bin')); self.assertEqual(len(caps), 82)
        for c in caps:
            h = c.name[:16]
            if f'{h}-s5-r0.bin' not in self.rv:
                continue
            with self.subTest(capture=h):
                a, b = self.compile(h), self.compile(h, '1')
                self.assertGreaterEqual(b['threads'], a['threads'], h)
                for k in ('gprs', 'spills', 'fills', 'scratch'):
                    self.assertLessEqual(b[k], a[k], (h, k))
                self.assertLessEqual(b['rounds'][1], a['rounds'][1], (h, 'raw waits'))
                self.assertLessEqual(b['rounds'][3], a['rounds'][3], (h, 'reorderable rounds'))

    def test_tags_limit_the_switch_and_order_unchanged(self):
        k48, k49 = self.K48, self.K49
        off48, off49 = self.compile(k48)['fnv'], self.compile(k49)['fnv']
        self.assertNotEqual(self.compile(k48, '1', tag='97efffb3', tags='97efffb3')['fnv'], off48)
        self.assertEqual(self.compile(k49, '1', tag='b1db88bf', tags='97efffb3')['fnv'], off49)
        self.assertEqual(self.compile(k48, '1', tags='97efffb3')['fnv'], off48)            # untagged compile
        self.assertEqual(self.compile(k48, '1', tag='97efffb3', tags='zz')['fnv'], off48)  # unparsable list
        # C-ROW absent: a C-ORDER compile is the 044a96b5d one (ORDERKEEP and binary as test_sched_order pins)
        o = self.compile(self.TRAVERSAL, order='1')
        self.assertEqual(o['rounds'][3], 2, o['rounds'])

    def test_receipt_describes_the_kept_result(self):
        r = self.compile(self.K48, '1', tag='97efffb3', tags='97efffb3')['receipt']
        self.assertIsNotNone(r)
        m = re.match(r'ORDERKEEP kept (\d+) waits (\d+)->(\d+) threads (\d+)->(\d+) instrs (\d+)->(\d+)$', r)
        self.assertTrue(m, r)
        self.assertEqual(int(m.group(1)), 1, r)
        self.assertLessEqual(int(m.group(3)), int(m.group(2)), r)
        self.assertGreaterEqual(int(m.group(5)), int(m.group(4)), r)


if __name__ == '__main__':
    unittest.main()
