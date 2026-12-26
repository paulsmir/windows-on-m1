"""KNOWN-SELECT, REPEAT-BARRIER, FLUSH-ONCE, ABS-MINMAX and LOOP-PRODUCT.

KNOWN-SELECT: a select whose outcome an earlier branch already settled is replaced by the branch's result.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: the pass drops a select although memory may have changed between the two reads of the flag (store,
  barrier, a store later in a loop, coherent access), or although the address, the guard, the direction or the selected
  value differs. Each case is built as NIR and given to the real pass;
- the kill word APPLE_AGX_KNOWN_SELECT=0 does not switch it off;
- GravityMark's culling kernels lose the gain (four kernels go back to 1024 threads with 16 to 24 fewer half
  registers), or the pass changes a kernel other than those four or makes one worse.
REPEAT-BARRIER: the second of two identical barriers with only arithmetic between them goes. Caught here: a barrier is
dropped although a shared load or store, another block, wider modes or another scope stands between or differs; the kill
word does not work; the pass changes a kernel by anything but one barrier.
FLUSH-ONCE: of the denormal flushes behind a chain of min/max only the last stays, none when the value goes only into
fadd, fmul or ffma. Caught here: a denormal reaches a store, a select, a compare or an unflushed min/max; the kill word
does not work; a kernel gets longer, loses threads or spills more.
ABS-MINMAX: min/max of two absolute values selects between the signed values. Caught here: the lighting kernel loses the
34 instructions it saves, a captured kernel loses threads, gains half registers or spills, a kernel without such a
min/max changes, or the kill word does not work.
LOOP-PRODUCT: factors that stay the same in a loop are multiplied once before it. Caught here: the lighting kernel's
sample loops keep their extra multiplies, any captured kernel needs more registers, threads or spills or runs more
instructions in its inner loops, or the kill word does not work.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import CAPS, INDEX_KILL, REGISTER_KILL, ROOT_VIEWS, WAIT_JUMP_KILL, clean_env

DEFAULTS = {'APPLE_AGX_SCHED_ROW': None, 'APPLE_AGX_LAYER_LICM': None, **dict.fromkeys(WAIT_JUMP_KILL),
            **dict.fromkeys(REGISTER_KILL), **INDEX_KILL}
REMOVED = {'same', 'same-inverted'}
KEPT = {'store-between', 'barrier-between', 'other-address', 'other-way-round', 'other-guard', 'coherent',
        'other-value', 'store-in-loop'}
# capture: (instructions, half registers, threads) without and with the pass
CULLING = {'289fbf2f9f0d0b9d': ((837, 127, 832), (792, 103, 1024)),
           '6cf11e8ab1db88bf': ((784, 111, 896), (737, 95, 1024)),
           'a8260e4297efffb3': ((768, 127, 832), (732, 103, 1024)),
           'e415b41eb74fd86e': ((865, 111, 896), (802, 95, 1024))}


class KnownSelect(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='known-select-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.binary = load(ROOT / 'tools/agx_shader_cost.py', 'ks_shader_cost').build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    def run_fixture(self, *args, **words):
        return subprocess.run([str(self.binary), *args], env=clean_env(**{**DEFAULTS, **words}), capture_output=True,
                              text=True, timeout=300, check=True).stdout.splitlines()

    def cases(self, **words):
        rows = [l.split() for l in self.run_fixture('--selftest-known-select', **words) if l.startswith('KNOWNSEL ')]
        return {r[2]: r[3] for r in rows}

    def test_only_the_settled_select_goes(self):
        self.assertEqual(self.cases(), {**dict.fromkeys(REMOVED, 'removed'), **dict.fromkeys(KEPT, 'kept')})

    def test_kill_word(self):
        self.assertEqual(self.cases(APPLE_AGX_KNOWN_SELECT='0'), dict.fromkeys(REMOVED | KEPT, 'kept'))

    def test_only_the_repeated_barrier_goes(self):
        def left(**words):
            rows = self.run_fixture('--selftest-repeat-barrier', **words)
            return {r.split()[2]: int(r.split()[3]) for r in rows if r.startswith('REPEATBAR ')}
        kept = dict.fromkeys(('arithmetic', 'store', 'load', 'wider-modes', 'memory-only', 'other-block'), 2)
        self.assertEqual(left(APPLE_AGX_REPEAT_BARRIER='0'), kept)
        self.assertEqual(left(), {**kept, 'arithmetic': 1})

    def test_a_flush_that_can_be_seen_stays(self):
        def left(**words):
            rows = self.run_fixture('--selftest-flush-once', **words)
            return {r.split()[2]: int(r.split()[3]) for r in rows if r.startswith('FLUSHONCE ')}
        kept = dict.fromkeys(('stored', 'ffma', 'select', 'compare', 'middle-stored', 'plain-max-stored'), 3)
        self.assertEqual(left(APPLE_AGX_FLUSH_ONCE='0'), kept)
        self.assertEqual(left(), {'stored': 1, 'ffma': 0, 'select': 1, 'compare': 1, 'middle-stored': 2,
                                  'plain-max-stored': 1})

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_kernels(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        names = sorted(n for n in views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)

        def row(name):
            out = []
            for words in ({'APPLE_AGX_KNOWN_SELECT': '0'}, {}, {'APPLE_AGX_REPEAT_BARRIER': '0'},
                          {'APPLE_AGX_FLUSH_ONCE': '0'}):
                line = next(l for l in self.run_fixture(str(CAPS / name), '--production', '--soft-fault-loads',
                                                        f'--root-views={views[name]}', **words) if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                out.append((get('binary-fnv'), tuple(int(get(k)) for k in ('instrs', 'gprs', 'threads')),
                            tuple(int(get(k)) for k in ('spills', 'fills', 'scratch'))))
            return name.split('-')[0], *out
        with ThreadPoolExecutor(4) as pool:
            rows = list(pool.map(row, names))
        self.assertEqual({n: (off[1], on[1]) for n, off, on, _, _ in rows if off != on},
                         {n: v for n, v in CULLING.items() if n in {r[0] for r in rows}})
        barrier = [(both[1], on[1]) for _, _, on, both, _ in rows if on != both]
        self.assertTrue(barrier)
        self.assertEqual({(a[0] - b[0], *a[1:]) for a, b in barrier}, {(1, *b[1:]) for _, b in barrier})
        flush = {n: (every, on) for n, _, on, _, every in rows if on != every}
        self.assertEqual(flush['0b37088fc5af950a'][0][1][0] - flush['0b37088fc5af950a'][1][1][0], 14)
        for name, (every, on) in flush.items():
            with self.subTest(capture=name):
                self.assertLess(on[1][0], every[1][0])
                self.assertGreaterEqual(on[1][2], every[1][2])
                self.assertLessEqual(on[2], every[2])


    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_absolute_minmax(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        bare = re.compile(r'\sfadd\s+\S+ \S+\.abs, -0\.0$', re.M)

        def row(name):
            out = []
            for words in ({'APPLE_AGX_ABS_MINMAX': '0'}, {}):
                rows = self.run_fixture(str(CAPS / name), '--production', '--soft-fault-loads', '--print-selected',
                                        f'--root-views={views[name]}', **words)
                line = next(l for l in rows if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                out.append((get('binary-fnv'), len(bare.findall('\n'.join(rows))),
                            {k: int(get(k)) for k in ('instrs', 'gprs', 'threads', 'spills', 'fills')}))
            return name.split('-')[0], *out
        with ThreadPoolExecutor(4) as pool:
            rows = list(pool.map(row, sorted(n for n in views if (CAPS / n).exists())))
        changed = {n: (off, on) for n, off, on in rows if off[0] != on[0]}
        lighting = changed['806ee7b1bdb1944a']
        self.assertEqual(lighting[0][2]['instrs'] - lighting[1][2]['instrs'], 34)
        for name, (off, on) in changed.items():
            with self.subTest(capture=name):
                self.assertLess(on[1], off[1])
                self.assertGreaterEqual(on[2]['threads'], off[2]['threads'])
                for k in ('gprs', 'spills', 'fills'):
                    self.assertLessEqual(on[2][k], off[2][k])


    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_loop_product(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        line = re.compile(r'\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)')

        def row(name):
            out = []
            for words in ({'APPLE_AGX_LOOP_PRODUCT': '0'}, {}):
                rows = self.run_fixture(str(CAPS / name), '--production', '--soft-fault-loads', '--print-selected',
                                        f'--root-views={views[name]}', **words)
                cost = next(l for l in rows if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
                code = rows[rows.index('SELECTED MAIN BEGIN'):rows.index('SELECTED MAIN END')]
                ins = [(int(m[1], 16), m[2], m[3]) for m in map(line.match, code) if m]
                loops = [(a + int(x.split()[0]), a) for a, op, x in ins if op == 'jmp_any']
                inside = sum(sum(b <= a <= e for b, e in loops) > 1 for a, _, _ in ins)  # loops in a loop: the samples
                out.append((get('binary-fnv'), inside, {k: int(get(k)) for k in ('gprs', 'threads', 'spills', 'fills')}))
            return name.split('-')[0], *out
        with ThreadPoolExecutor(4) as pool:
            rows = list(pool.map(row, sorted(n for n in views if (CAPS / n).exists())))
        changed = {n: (off, on) for n, off, on in rows if off[0] != on[0]}
        self.assertIn('806ee7b1bdb1944a', changed)
        for name, (off, on) in changed.items():
            with self.subTest(capture=name):
                self.assertLess(on[1], off[1])
                self.assertGreaterEqual(on[2]['threads'], off[2]['threads'])
                for k in ('gprs', 'spills', 'fills'):
                    self.assertLessEqual(on[2][k], off[2][k])
        off, on = changed['806ee7b1bdb1944a']
        self.assertGreaterEqual(off[1] - on[1], 32)  # 16 sample loops, two multiplies each


if __name__ == '__main__':
    unittest.main()
