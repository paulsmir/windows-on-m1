"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
L1 (APPLE_AGX_SHARED_LOAD_CSE=1) replaces a compute load_shared with the value of an earlier load_shared of the same
bytes. That is only correct when nothing can change those bytes between the two loads as seen by this invocation. The
test fails if the pass merges:
- across a store that overlaps the bytes, a store with an unknown address, or a shared atomic;
- across a barrier of any kind (execution or memory-only);
- into a loop whose body writes the bytes after the second load (back edge), also through a nested loop;
- when the first load does not dominate the second;
- loads of other bytes, of another bit size, or an unknown offset across any workgroup write.
It also fails if the pass stops merging the legal cases (nothing between, a disjoint store between, a prefix component,
the same SSA offset, a write-free loop), if the switch acts on any value other than exactly "1", if switching it off
changes any of the 82 GravityMark compute compiles (binary FNV pinned from the base compiler 48429593f), if I1's cases
change with both switches on, or if the real k48 / traversal / k49 compiles change from their recorded off / on values
(local loads must drop and occupancy hold; the recorded instruction and register costs are pinned exactly).
L1 r2 invariant (architect 2026-12-03, SHARED-LOAD-CSE-L1-R2.md): with the switch on, no GravityMark compute kernel
compiles to fewer threads or more raw waits than the same kernel with it off (EXP3071: L1 as compiled cost +0.17 ms per
frame; de951f8f fell from 832 to 768 threads and fc87b286 gained a wait). The keep rule ("1") must give, per kernel,
exactly the measurement-only L1 result ("2") when that holds threads and raw waits, else exactly the off binary; the
L1KEEP receipt must say so; APPLE_AGX_SHARED_LOAD_CSE_TAGS must limit L1 to the named kernels and give an untagged compile
no L1 (fail closed).
"""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_dxbc_to_nir import local_tree

_EXPS = local_tree('experiments')
CAPS = (_EXPS / 'EXP1969-no-wait/evidence/shader-capture') if _EXPS else Path('/nonexistent')
DATA = Path(__file__).with_name('data')
OFF_PIN = DATA / 'l1_gm_compute_off_fnv.json'
REAL_PIN = DATA / 'l1_real_kernels.json'
ROOT_VIEWS = DATA / 'l1_root_views.json'
# Hand-written contract per --synthetic-shared-cse mode (tests/dxil_agx_cost_fixture.c): tested loads left with the
# switch on. Every mode leaves 2 with it off; the fixture itself exits 4 when it does not (the two loads sit in
# different blocks, because the default shared-load vectorizer already merges same-block re-reads).
MERGED = {0: 'nothing between', 8: 'disjoint store between', 9: 'prefix component of a vec2 load',
          11: 'same SSA offset', 13: 'loop without workgroup writes'}
KEPT = {1: 'overlapping store between', 2: 'unknown-address store between', 3: 'shared atomic between',
        4: 'execution barrier between', 5: 'memory-only barrier between', 6: 'loop body stores the slot after the load',
        7: 'first load not dominating', 10: 'other bytes', 12: 'unknown offset with a store between',
        14: 'bit size differs', 15: 'nested loop: the inner body stores the slot after the load',
        16: 'nested loop: the outer body stores the slot after the inner loop'}
# Real kernels (hash, root views); off / on values (lload, instrs, gprs, threads) recorded from the first compile of
# this pass in REAL_PIN, not assumed.
KERNELS = {'k48': ('a8260e4297efffb3', '1f,3'), 'traversal': ('97ae4b027aa43c6c', '7f,3'),
           'k49': ('6cf11e8ab1db88bf', '1f,3')}


WAIT_JUMP_KILL = {'APPLE_AGX_WAIT_SINGLE_SLOT': '0', 'APPLE_AGX_WAIT_GLOBAL': '0', 'APPLE_AGX_JMP_NONE_COST': '19'}


# The register switches and C-ORDER, default on since EXP3244 (tests/test_register_defaults.py tests the defaults), and
# KNOWN-SELECT, REPEAT-BARRIER, FLUSH-ONCE, ABS-MINMAX and LOOP-PRODUCT, on by default from their first package (tests/test_known_select.py),
# EARLY-BREAK, default on since EXP3257 (tests/test_early_break.py), and the planet passes and SHARED-NARROW, default on
# since EXP3260 (tests/test_partial_unroll.py, test_loop_order.py, test_shared_narrow.py)
PLANET_KILL = {'APPLE_AGX_PARTIAL_UNROLL': '0', 'APPLE_AGX_NEG_PRODUCT': '0', 'APPLE_AGX_LOOP_ORDER': '0',
               'APPLE_AGX_SHARED_NARROW': '0'}
# SHARED-INDEX, NEST-IF and STORE-DIRECT: off here whatever their default is (tests/test_shared_index.py, test_nest_if.py
# and test_store_direct.py test the switches and the default the source declares)
INDEX_KILL = {'APPLE_AGX_SHARED_INDEX': '0', 'APPLE_AGX_NEST_IF': '0', 'APPLE_AGX_STORE_DIRECT': '0'}
REGISTER_KILL = {'APPLE_AGX_RA_DEMAND': '0', 'APPLE_AGX_NARROW_TEX': '0', 'APPLE_AGX_SCHED_TIGHT': '0',
                 'APPLE_AGX_SHARED_MIX': '0', 'APPLE_AGX_SCHED_ORDER': '0', 'APPLE_AGX_KNOWN_SELECT': '0',
                 'APPLE_AGX_REPEAT_BARRIER': '0', 'APPLE_AGX_FLUSH_ONCE': '0',
                 'APPLE_AGX_ABS_MINMAX': '0',
                 'APPLE_AGX_LOOP_PRODUCT': '0', 'APPLE_AGX_EARLY_BREAK': '0', **PLANET_KILL, **INDEX_KILL}


def clean_env(**extra):
    """The fixture's environment without inherited APPLE_AGX_* switches. C-ROW is on by default since its promotion
    (EXP3084); the feature tests that pin compiles against the pre-promotion standing get its kill switch
    APPLE_AGX_SCHED_ROW=0 unless they name APPLE_AGX_SCHED_ROW themselves (None there = unset = the promoted default;
    tests/test_sched_row.py tests the default). Likewise LAYER-LICM, default on since EXP3137: its kill switch
    APPLE_AGX_LAYER_LICM=0 unless named (tests/test_layer_licm.py tests the default). Likewise the wait placement and
    the jump cost, default on since EXP3218 (tests/test_wait_jump_defaults.py tests the defaults),
    and REGISTER_KILL."""
    env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_') and k != 'AGX_MESA_DEBUG'}
    if 'APPLE_AGX_SCHED_ROW' not in extra:
        env['APPLE_AGX_SCHED_ROW'] = '0'
    if 'APPLE_AGX_LAYER_LICM' not in extra:
        env['APPLE_AGX_LAYER_LICM'] = '0'
    for name, kill in {**WAIT_JUMP_KILL, **REGISTER_KILL}.items():
        if name not in extra:
            env[name] = kill
    env.update({k: v for k, v in extra.items() if v is not None})
    return env


class SharedLoadCse(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='shared-load-cse-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'l1_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    def run_fixture(self, args, **env):
        run = subprocess.run([str(self.binary), *args], env=clean_env(**env), capture_output=True, text=True,
                             timeout=300)
        self.assertEqual(run.returncode, 0, run.stderr[-3000:])
        return run.stdout

    def loads(self, setting, mode):
        out = self.run_fixture([f'--synthetic-shared-cse={mode}', '--no-d3d-robust'],
                               APPLE_AGX_SHARED_LOAD_CSE=setting)
        counts = [int(l.split()[1]) for l in out.splitlines() if l.startswith('CSE_LOADS ')]
        self.assertEqual(len(counts), 1, out[-2000:])
        return counts[0]

    def test_contract_covers_every_mode(self):
        self.assertEqual(sorted([*MERGED, *KEPT]), list(range(17)))

    def test_legal_rereads_are_merged(self):
        for mode, why in MERGED.items():
            with self.subTest(mode=mode, why=why):
                self.assertEqual(self.loads('0', mode), 2)
                self.assertEqual(self.loads('1', mode), 1, why)
                self.assertEqual(self.loads('2', mode), 1, why)

    def test_illegal_rereads_are_kept(self):
        for mode, why in KEPT.items():
            with self.subTest(mode=mode, why=why):
                self.assertEqual(self.loads('0', mode), 2)
                self.assertEqual(self.loads('1', mode), 2, why)
                self.assertEqual(self.loads('2', mode), 2, why)

    def test_only_exactly_one_or_two_enables_the_pass(self):
        for value in (None, '', '0', '3', '10', '12', 'true', '1 ', '2 '):
            with self.subTest(value=value):
                self.assertEqual(self.loads(value, 0), 2)

    def test_i1_cases_unchanged_with_both_switches(self):
        from test_d3d12_shared_forward import FORWARDED, KEPT as I1_KEPT
        for mode in sorted([*FORWARDED, *I1_KEPT]):
            with self.subTest(mode=mode):
                args = [f'--synthetic-shared-forward={mode}', '--no-d3d-robust']
                self.assertEqual(self.run_fixture(args, APPLE_AGX_SHARED_FORWARD='1', APPLE_AGX_SHARED_LOAD_CSE='1'),
                                 self.run_fixture(args, APPLE_AGX_SHARED_FORWARD='1'))

    def fnv(self, capture, setting):
        out = self.run_fixture([str(capture), '--soft-fault-loads'], APPLE_AGX_SHARED_LOAD_CSE=setting)
        line = next((l for l in out.splitlines() if l.startswith('COST ')), '')
        m = re.search(r'\bbinary-fnv (\S+)', line)
        return m.group(1) if m else None

    @unittest.skipUnless(OFF_PIN.exists() and CAPS.exists(), 'GravityMark captures or off pin not on this host')
    def test_off_is_byte_identical_on_all_gm_compute_compiles(self):
        pin = json.loads(OFF_PIN.read_text())
        caps = sorted(CAPS.glob('*-s5-r0.bin'))
        self.assertEqual(len(caps), 82)
        self.assertEqual(sorted(pin), [c.name for c in caps])
        for c in caps:
            for value in (None, '0'):
                with self.subTest(capture=c.name, value=value):
                    self.assertEqual(self.fnv(c, value), pin[c.name])

    def real(self, setting, h, rv):
        out = self.run_fixture([str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={rv}',
                                '--soft-fault-loads', '--print-selected'], APPLE_AGX_SHARED_LOAD_CSE=setting)
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        ops = re.findall(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(\S+)', main, re.M)
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        field = lambda k: int(re.search(rf'\b{k} (\d+)', cost).group(1))
        return [ops.count('lload'), field('instrs'), field('gprs'), field('threads')]

    def prod(self, capture, rv, setting, *extra, **env):
        """(threads, raw waits, binary fnv, stdout) of one production compile; raw waits = every wait of the main part,
        the keep rule's metric (agx_win32_raw_waits)."""
        out = self.run_fixture([str(capture), '--production', f'--root-views={rv}', '--soft-fault-loads',
                                '--print-selected', *extra], APPLE_AGX_SHARED_LOAD_CSE=setting, **env)
        main = out.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        ops = re.findall(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(\S+)', main, re.M)
        cost = next(l for l in out.splitlines() if l.startswith('COST '))
        return (int(re.search(r'\bthreads (\d+)', cost).group(1)), ops.count('wait'),
                re.search(r'\bbinary-fnv (\S+)', cost).group(1), out)

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_switch_on_never_lowers_occupancy_or_adds_waits(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        caps = sorted(CAPS.glob('*-s5-r0.bin'))
        self.assertEqual(sorted(views), [c.name for c in caps])
        for c in caps:
            with self.subTest(capture=c.name):
                off, on = self.prod(c, views[c.name], '0'), self.prod(c, views[c.name], '1')
                self.assertGreaterEqual(on[0], off[0], 'threads must not drop with L1 on')
                self.assertLessEqual(on[1], off[1], 'raw waits must not rise with L1 on')

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_keep_rule_is_level_two_or_the_exact_off_binary(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        fallbacks = []
        for c in sorted(CAPS.glob('*-s5-r0.bin')):
            with self.subTest(capture=c.name):
                off, two, one = (self.prod(c, views[c.name], v) for v in ('0', '2', '1'))
                holds = two[0] >= off[0] and two[1] <= off[1]
                self.assertEqual(one[2], two[2] if holds else off[2])
                if not holds:
                    fallbacks.append(c.name[:16])
        # regression case from EXP3071 (production ON list): the kernel that lost a thread bucket falls back
        self.assertIn('de951f8f520e6881', fallbacks)

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_keep_receipt(self):
        c = CAPS / 'de951f8f520e6881-s5-r0.bin'
        rv = json.loads(ROOT_VIEWS.read_text())['root_views'][c.name]
        line = lambda out: next(l for l in out.splitlines() if l.startswith('L1KEEP '))
        one = line(self.prod(c, rv, '1', '--tag=520e6881')[3])
        two = line(self.prod(c, rv, '2', '--tag=520e6881')[3])
        self.assertRegex(one, r'^L1KEEP level 1 replaced [1-9]\d* kept 0 threads 832->768 waits \d+->\d+ nest 1$')
        self.assertRegex(two, r'^L1KEEP level 2 replaced [1-9]\d* kept 1 threads 832->768 waits \d+->\d+ nest 1$')
        self.assertNotIn('L1KEEP ', self.prod(c, rv, '0', '--tag=520e6881')[3])

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_tags_limit_l1_and_fail_closed(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        k48, k49 = (CAPS / f'{h}-s5-r0.bin' for h in ('a8260e4297efffb3', '6cf11e8ab1db88bf'))
        fnv = lambda c, *a, **e: self.prod(c, views[c.name], '2', *a, **e)[2]
        off = lambda c: self.prod(c, views[c.name], '0')[2]
        sel = {'APPLE_AGX_SHARED_LOAD_CSE_TAGS': '97efffb3'}
        self.assertEqual(fnv(k48, '--tag=97efffb3', **sel), fnv(k48))
        self.assertNotEqual(fnv(k48), off(k48))
        self.assertEqual(fnv(k49, '--tag=b1db88bf', **sel), off(k49))
        self.assertEqual(fnv(k48, **sel), off(k48), 'an untagged compile gets no L1 when TAGS is set')
        self.assertEqual(fnv(k48, '--tag=97efffb3', APPLE_AGX_SHARED_LOAD_CSE_TAGS='zz'), off(k48))

    @unittest.skipUnless(REAL_PIN.exists() and CAPS.exists(), 'GravityMark captures or recorded kernel values missing')
    def test_real_kernels_drop_rereads_without_cost(self):
        pin = json.loads(REAL_PIN.read_text())
        for name, (h, rv) in KERNELS.items():
            with self.subTest(kernel=name):
                off, on = self.real('0', h, rv), self.real('1', h, rv)
                self.assertEqual(off, pin[name]['off'])
                self.assertEqual(on, pin[name]['on'])
                self.assertLess(on[0], off[0], 'local loads must drop')
                self.assertGreaterEqual(on[3], off[3], 'occupancy must not drop')
                # instructions / registers are pinned exactly, not bounded: traversal +8 half-registers at held
                # occupancy and k49 +10 instructions are known offline costs; hardware time decides (architect 2026-12-03)


if __name__ == '__main__':
    unittest.main()
