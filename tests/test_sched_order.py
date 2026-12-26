"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C-ORDER (APPLE_AGX_SCHED_ORDER=1, K48-MT-COMPILER-DESIGN.md section L): the pinned bottom-up scheduler places an
independent device load right after the consumer of the previous load, so agx_insert_waits puts a wait between them and
the kernel pays one exposed memory latency per load ("serial rounds"; traversal 97ae4b02 B1 tail: load, wait,
threadgroup stores, next load, four times; Apple's m183 issues them together). The test fails if:
- with the switch on, the traversal (97ae4b02/7aa43c6c) compile keeps more than 3 reorderable rounds (a wait that
  retires a load, followed in the same straight-line block by a load whose address does not depend on a retired load's
  result; off 12), k48 (a8260e42/97efffb3) keeps any (off 1), or k49 (6cf11e8a/b1db88bf) keeps more than 11 or not fewer
  than off (off 14; the design target 4 is missed, K48-MT-COMPILER-DESIGN.md section P);
- any of the 82 GravityMark compute compiles with the switch on loses threads, gains GPRs, spills / fills / scratch, gains
  a raw wait or gains reorderable rounds (the keep rule: a variant that breaks one of these must not be kept);
- any value other than exactly "0" switches it off, "0" does not, or APPLE_AGX_SCHED_ORDER_TAGS does not limit the switch to the
  named kernels (an untagged compile and an unparsable list must give the off binary);
- a kernel whose C-ORDER variant is refused loses its default C-ROW result (the two share one extra compile);
- the ORDERKEEP receipt of a tagged compile does not describe the kept result (kept 1, raw waits not above off).
"""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

LINE = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)$')
CF = ('if', 'else', 'pop_exec', 'jmp', 'while', 'stop', 'break', 'call', 'ret')
NOWRITE = ('store', 'lstore', 'stack_store', 'st_tile', 'wait', 'barrier') + CF


def regs(s):
    return {int(x) for x in re.findall(r'\br(\d+)', s)}


def rounds(main):
    """(device loads, raw waits, dependent rounds, reorderable rounds) of a fixture listing, linear order inside
    straight-line blocks: a round boundary is a wait that retires a load followed by a load before any branch or
    barrier; it is dependent when the next load's address registers carry a retired load's result (taint through
    every register write), else reorderable."""
    pend = []; taint = {}; lid = 0; armed = None; loads = waits = dep = ind = 0
    for line in main.splitlines():
        m = LINE.match(line)
        if not m:
            continue
        op = m.group(2); args = [a.strip() for a in m.group(3).split(',')]
        if op == 'barrier' or op.startswith(CF):
            armed = None
        if op == 'wait':
            waits += 1
            ret = {p[1] for p in pend if p[0] == args[0]}; pend = [p for p in pend if p[0] != args[0]]
            if ret:
                armed = ret | (armed or set())
            continue
        if op == 'load' and len(args) >= 6:
            loads += 1; lid += 1
            if armed is not None:
                t = set().union(*[taint.get(r, set()) for r in regs(','.join(args[1:3]))])
                if t & armed:
                    dep += 1
                else:
                    ind += 1
                armed = None
            for r in regs(args[0]):
                taint[r] = {lid}
            pend.append((args[-1], lid)); continue
        if op.startswith(NOWRITE) or not args or not re.match(r'^r\d', args[0]):
            continue
        t = set().union(*[taint.get(r, set()) for r in regs(','.join(args[1:]))])
        for r in regs(args[0]):
            if t:
                taint[r] = set(t)
            else:
                taint.pop(r, None)
    return loads, waits, dep, ind


class RoundCounter(unittest.TestCase):
    def test_counts_reorderable_and_dependent_rounds(self):
        main = '\n'.join([
            '0: 00 load r2, du6, r0, i32, x, a',
            '8: 00 wait a',
            '10: 00 store r2, u0, 0, i32, x',
            '18: 00 load r4, du6, r1, i32, x, a',      # independent of r2: reorderable
            '20: 00 wait a',
            '28: 00 iadd r6, r4, 1',
            '30: 00 load r8, du6, r6, i32, x, a',      # address from r4: dependent
            '38: 00 wait a',
            '40: 00 if r0l, ueq, r1, 0, 1',
            '48: 00 load r9, du6, r1, i32, x, a',      # after a branch: not a round
        ])
        self.assertEqual(rounds(main), (4, 3, 1, 1))


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class SchedOrder(unittest.TestCase):
    TRAVERSAL, K49, K48 = '97ae4b027aa43c6c', '6cf11e8ab1db88bf', 'a8260e4297efffb3'

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='sched-order-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'corder_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.rv = json.load(open(ROOT_VIEWS))['root_views']
        cls.cache = {}

    def compile(self, h, setting=None, tag=None, tags=None, mc1=None, mc1_tags=None, row='0'):
        key = (h, setting, tag, tags, mc1, mc1_tags, row)
        if key in self.cache:
            return self.cache[key]
        rv = self.rv.get(f'{h}-s5-r0.bin')
        self.assertTrue(rv, f'no root views for {h}')
        args = [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={rv}', '--soft-fault-loads', '--print-selected']
        if tag:
            args.append(f'--tag={tag}')
        run = subprocess.run([str(self.binary), *args],
                             env=clean_env(APPLE_AGX_SCHED_ORDER='0' if setting is None else setting, APPLE_AGX_SCHED_ORDER_TAGS=tags,
                                           APPLE_AGX_SPLIT_MEM_CHAINS=mc1, APPLE_AGX_SPLIT_MEM_CHAINS_TAGS=mc1_tags,
                                           APPLE_AGX_SCHED_ROW=row),
                             capture_output=True, text=True, timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        out = run.stdout
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        receipt = next((l for l in out.splitlines() if l.startswith('ORDERKEEP ')), None)
        r = {'threads': int(f('threads')), 'gprs': int(f('gprs')), 'spills': int(f('spills')), 'fills': int(f('fills')),
             'scratch': int(f('scratch')), 'fnv': f('binary-fnv'), 'rounds': rounds(main), 'receipt': receipt}
        self.cache[key] = r
        return r

    def test_only_exactly_zero_kills(self):
        on = self.compile(self.TRAVERSAL, '1')['fnv']
        self.assertNotEqual(self.compile(self.TRAVERSAL, '0')['fnv'], on)
        for value in ('', '2', ' 0', '0 ', 'false'):
            with self.subTest(value=value):
                self.assertEqual(self.compile(self.TRAVERSAL, value)['fnv'], on)

    def test_traversal_and_k49_lose_serial_rounds(self):
        for name, h, bound in (('traversal', self.TRAVERSAL, 3), ('k48', self.K48, 0), ('k49', self.K49, 11)):
            with self.subTest(kernel=name):
                a, b = self.compile(h), self.compile(h, '1')
                self.assertLessEqual(b['rounds'][3], bound, (name, a['rounds'], b['rounds']))
                self.assertLess(b['rounds'][3], a['rounds'][3], (name, 'strictly fewer rounds than off'))
                self.assertLessEqual(b['rounds'][1], a['rounds'][1], (name, 'raw waits'))
                self.assertGreaterEqual(b['threads'], a['threads'])
                for k in ('spills', 'fills', 'scratch'):
                    self.assertLessEqual(b[k], a[k], (name, k))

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

    def test_refused_order_keeps_the_row_result(self):
        """C-ORDER and C-ROW (on by default, row=None) share one extra compile. A kernel that gets C-ROW by default and whose
        C-ORDER variant the keep rule refuses must get exactly its default compile, not the plain one; that loss is
        invisible in waits, registers and instruction counts (C-ROW changes only the order of issue)."""
        fell_back = 0
        for mc1 in (None, '1'):
            for c in sorted(CAPS.glob('*-s5-r0.bin')):
                h = c.name[:16]
                if c.name not in self.rv:
                    continue
                with self.subTest(capture=h, mc1=mc1):
                    plain, default = (self.compile(h, mc1=mc1, row=row)['fnv'] for row in ('0', None))
                    on = self.compile(h, '1', mc1=mc1, row=None)['fnv']
                    if default != plain:
                        self.assertNotEqual(on, plain, 'the refused C-ORDER cost the kernel its C-ROW result')
                        fell_back += on == default
        self.assertGreater(fell_back, 0, 'no refused C-ORDER variant: the fallback is not exercised')

    def test_tags_limit_the_switch_and_fail_closed(self):
        tr, k49 = self.TRAVERSAL, self.K49
        off_tr, off_49 = self.compile(tr)['fnv'], self.compile(k49)['fnv']
        self.assertNotEqual(self.compile(tr, '1', tag='7aa43c6c', tags='7aa43c6c')['fnv'], off_tr)
        self.assertEqual(self.compile(k49, '1', tag='b1db88bf', tags='7aa43c6c')['fnv'], off_49)
        self.assertEqual(self.compile(tr, '1', tags='7aa43c6c')['fnv'], off_tr)            # untagged compile: no C-ORDER
        self.assertEqual(self.compile(tr, '1', tag='7aa43c6c', tags='zz')['fnv'], off_tr)  # unparsable list

    def test_mc1_tags_limit_the_split_and_fail_closed(self):
        """MC1 alone with the ORDER arms' TAGS (the attribution arm): unset = every kernel (as before), a list limits it,
        an untagged compile under a list and an unparsable list select nothing."""
        tr = self.TRAVERSAL
        off, on = self.compile(tr)['fnv'], self.compile(tr, mc1='1')['fnv']
        self.assertNotEqual(on, off)
        self.assertEqual(self.compile(tr, mc1='1', tag='7aa43c6c', mc1_tags='7aa43c6c')['fnv'], on)
        self.assertEqual(self.compile(tr, mc1='1', tag='7aa43c6c', mc1_tags='b1db88bf')['fnv'], off)
        self.assertEqual(self.compile(tr, mc1='1', mc1_tags='7aa43c6c')['fnv'], off)
        self.assertEqual(self.compile(tr, mc1='1', tag='7aa43c6c', mc1_tags='zz')['fnv'], off)

    def test_receipt_describes_the_kept_result(self):
        r = self.compile(self.TRAVERSAL, '1', tag='7aa43c6c', tags='7aa43c6c')['receipt']
        self.assertIsNotNone(r)
        m = re.match(r'ORDERKEEP kept (\d+) waits (\d+)->(\d+) threads (\d+)->(\d+) instrs (\d+)->(\d+)$', r)
        self.assertTrue(m, r)
        kept, w0, w1, t0, t1 = (int(m.group(i)) for i in range(1, 6))
        self.assertEqual(kept, 1, r)
        self.assertLessEqual(w1, w0, r)
        self.assertGreaterEqual(t1, t0, r)
        self.assertIsNone(self.compile(self.TRAVERSAL, '1')['receipt'])  # untagged: no receipt line


if __name__ == '__main__':
    unittest.main()
