"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-ROW (side note K48-ORDER-SLOT-DESIGN.md section 3, EXP3082 K48SO: the row-load order carries k48 segment M; promoted
after EXP3084 KIT-CROW: on for every compute function, APPLE_AGX_SCHED_ROW=0 = the production kill switch, no tag list):
the pinned bottom-up scheduler interleaves an independent load group with its address arithmetic (iadd, load, iadd,
load, ...), so each address computation sits between two issued loads and the allocator reuses the address register
while the previous load still reads it. SM's hand form (EXP3079 / EXP3082) computes the addresses first and issues the
loads back to back. The test fails if:
- by default k48 (a8260e4297efffb3) keeps the row gaps of its interleaved load groups (a load preceded, since the
  previous load and without a wait, by an ALU instruction that writes one of its address registers; the count must fall
  by at least 2 against the kill switch), or traversal / k49 gain row gaps;
- with VECLICM on or killed, any of the 82 GravityMark compute compiles loses threads or gains GPRs, spills / fills /
  scratch, instructions (after RC122 packing on both sides: 2308298b packs 2329 -> 2327 only without C-ROW), code
  bytes, a raw wait or reorderable rounds against its C-ROW kill-switch compile in the same VECLICM state (the C-ROW
  keep rule; VECLICM decides before C-ROW, architect ruling 2026-12-04 on the order defect: with C-ROW deciding first,
  de951f8f shipped 1188 instructions against 1187 with C-ROW killed);
- by default any of the 82 comes later in the order (more threads first, then fewer GPRs, spills, fills, scratch,
  instructions, code bytes) than its compile with APPLE_AGX_VEC_LICM=0 or with both kill switches (a kernel where
  C-ROW helps the plain variant more than the VECLICM one fails here and is reported, not patched around);
- with VECLICM killed, the compile of the 82 differs from the full C-ROW compile (tests/data/crow_promoted_fnv.json: the 288b9838a
  C-ROW compile of every kernel, without the skip, reduced to the kill-switch binary where it grew), i.e. the skip of a
  C-ROW compile that cannot change anything is not byte-identical, or a skipped kernel's binary is not the kill-switch
  binary, or fewer than 30 of the 82 extra compiles are skipped;
- any value other than exactly "0" disables it, APPLE_AGX_SCHED_ROW_TAGS still limits it, or the kill switch changes a
  C-ORDER compile;
- the ORDERKEEP receipt of a kept C-ROW compile does not describe the kept result.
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

PROMOTED = ROOT / 'tests/data/crow_promoted_fnv.json'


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

    def compile(self, h, row=None, tag=None, tags=None, order=None, vec=None):
        key = (h, row, tag, tags, order, vec)
        if key in self.cache:
            return self.cache[key]
        args = [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={self.rv[f"{h}-s5-r0.bin"]}',
                '--soft-fault-loads', '--print-selected', f'--tag={tag or h[8:]}']
        run = subprocess.run([str(self.binary), *args],
                             env=clean_env(APPLE_AGX_SCHED_ROW=row, APPLE_AGX_SCHED_ROW_TAGS=tags, APPLE_AGX_SCHED_ORDER=order,
                                           APPLE_AGX_VEC_LICM=vec),
                             capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        out = run.stdout
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        r = {'threads': int(f('threads')), 'gprs': int(f('gprs')), 'spills': int(f('spills')), 'fills': int(f('fills')),
             'scratch': int(f('scratch')), 'instrs': int(f('instrs')), 'code': int(f('code')), 'fnv': f('binary-fnv'),
             'rounds': rounds(main), 'gaps': row_gaps(main), 'skip': 'ROWSKIP 1' in out.splitlines(),
             'receipt': next((l for l in out.splitlines() if l.startswith('ORDERKEEP ')), None)}
        self.cache[key] = r
        return r

    def test_only_exactly_zero_kills(self):
        on, off = self.compile(self.K48)['fnv'], self.compile(self.K48, '0')['fnv']
        self.assertNotEqual(on, off)
        for value in ('1', '2', ' 0', '0 ', 'false', ''):
            with self.subTest(value=value):
                self.assertEqual(self.compile(self.K48, value)['fnv'], on)

    def test_k48_rows_issue_back_to_back(self):
        a, b = self.compile(self.K48, '0'), self.compile(self.K48)
        self.assertLessEqual(b['gaps'], a['gaps'] - 2, (a['gaps'], b['gaps']))
        for name, h in (('traversal', self.TRAVERSAL), ('k49', self.K49)):
            with self.subTest(kernel=name):
                self.assertLessEqual(self.compile(h)['gaps'], self.compile(h, '0')['gaps'], name)

    def caps(self):
        caps = sorted(CAPS.glob('*-s5-r0.bin')); self.assertEqual(len(caps), 82)
        return [c.name[:16] for c in caps if c.name in self.rv]

    def test_all_gm_compute_compiles_keep_rule(self):
        for h in self.caps():
            with self.subTest(capture=h):
                for vec in ('0', None):
                    a, b = self.compile(h, '0', vec=vec), self.compile(h, vec=vec)
                    self.assertGreaterEqual(b['threads'], a['threads'], (h, vec))
                    for k in ('gprs', 'spills', 'fills', 'scratch', 'instrs', 'code'):
                        self.assertLessEqual(b[k], a[k], (h, vec, k))
                    self.assertLessEqual(b['rounds'][1], a['rounds'][1], (h, vec, 'raw waits'))
                    self.assertLessEqual(b['rounds'][3], a['rounds'][3], (h, vec, 'reorderable rounds'))

    @staticmethod
    def order_key(r):
        return (-r['threads'], r['gprs'], r['spills'], r['fills'], r['scratch'], r['instrs'], r['code'])

    def test_default_not_later_than_any_kill_switch(self):
        for h in self.caps():
            d = self.compile(h)
            for kill in (dict(row='0'), dict(vec='0'), dict(row='0', vec='0')):
                with self.subTest(capture=h, kill=kill):
                    self.assertLessEqual(self.order_key(d), self.order_key(self.compile(h, **kill)), (h, kill))

    @unittest.skipUnless(PROMOTED.exists(), 'promoted C-ROW pin missing')
    def test_default_is_the_full_crow_compile_and_the_skip_is_byte_identical(self):
        pin = json.loads(PROMOTED.read_text())
        skipped = 0
        for h in self.caps():
            with self.subTest(capture=h):
                b = self.compile(h, vec='0')
                self.assertEqual(b['fnv'], pin[f'{h}-s5-r0.bin'])
                if b['skip']:
                    skipped += 1
                    self.assertEqual(b['fnv'], self.compile(h, '0', vec='0')['fnv'])
        self.assertGreaterEqual(skipped, 30)

    def test_no_tag_list_and_order_unchanged_when_killed(self):
        # the promoted default ignores APPLE_AGX_SCHED_ROW_TAGS (portable: no per-kernel list)
        self.assertEqual(self.compile(self.K49, tags='97efffb3')['fnv'], self.compile(self.K49)['fnv'])
        self.assertEqual(self.compile(self.K48, tags='zz')['fnv'], self.compile(self.K48)['fnv'])
        # killed: a C-ORDER compile is the 044a96b5d one (ORDERKEEP and binary as test_sched_order pins)
        o = self.compile(self.TRAVERSAL, row='0', order='1')
        self.assertEqual(o['rounds'][3], 2, o['rounds'])

    def test_receipt_describes_the_kept_result(self):
        r = self.compile(self.K48, vec='0')['receipt']
        self.assertIsNotNone(r)
        m = re.match(r'ORDERKEEP kept (\d+) waits (\d+)->(\d+) threads (\d+)->(\d+) instrs (\d+)->(\d+)$', r)
        self.assertTrue(m, r)
        self.assertEqual(int(m.group(1)), 1, r)
        self.assertLessEqual(int(m.group(3)), int(m.group(2)), r)
        self.assertGreaterEqual(int(m.group(5)), int(m.group(4)), r)
        self.assertLessEqual(int(m.group(7)), int(m.group(6)), r)


if __name__ == '__main__':
    unittest.main()
