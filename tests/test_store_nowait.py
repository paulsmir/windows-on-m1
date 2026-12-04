"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
STORE-NOWAIT (gap review 2026-12-04; APPLE_AGX_STORE_NOWAIT=2 exactly, default OFF;
mesa/scripts/native-asahi-latency-schedule.py):
the stock wait pass drains every scoreboard slot at the end of each block, and a device store, which has no
destination register, is closed only by that drain or by the 8-pending overflow. Apple's compiler never waits for a
device store. With the switch a device store is not counted as pending, so it causes no wait of its own; the slot
choice and every rule for loads, atomics and barriers stay the stock ones. This test fails if:
- with the switch unset or any value other than exactly "2" a kernel is not the default compile (RED side: the three
  C0 loop kernels then hold 3 waits each whose only pending operation is a device store);
- with the switch on those kernels still hold such a wait, or lose anything but wait instructions (the instruction
  count must fall by exactly the number of waits removed; threads, half-registers and spills must not move);
- with the switch on any of the 82 GravityMark compute compiles gains instructions, half-registers or spills or loses
  threads, or the set of kernels it changes or their binaries differ from tests/data/store_nowait_fnv.json.
HARDWARE CAVEAT: that a device store needs no wait is read from Apple's compiled code, not measured on our stack.
"""
from pathlib import Path
import collections
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

PIN = ROOT / 'tests/data/store_nowait_fnv.json'
LOOP_KERNELS = ('a8260e4297efffb3', '6cf11e8ab1db88bf', '97ae4b027aa43c6c')
LINE = re.compile(r'\s*[0-9a-f]+:\s+[0-9a-f]+\s+(\S+)\s*(.*)')


def waits(main):
    """(wait instructions, waits whose only pending operation on their slot is a device store), in listing order."""
    pending = collections.defaultdict(set)
    total = store_only = 0
    for line in main.splitlines():
        m = LINE.match(line)
        if not m:
            continue
        op, args = m.group(1), m.group(2).strip()
        slot = args.split(', ')[-1]
        if op in ('load', 'store', 'atomic') and slot in ('a', 'b'):
            pending[slot].add(op)
        elif op == 'wait':
            total += 1
            store_only += pending[args] == {'store'}
            pending[args] = set()
    return total, store_only


class StoreNowait(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='store-nowait-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'store_nowait_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            raise unittest.SkipTest('GravityMark captures or root views missing')
        with open(ROOT_VIEWS) as f:
            cls.rv = json.load(f)['root_views']
        with open(PIN) as f:
            cls.pin = json.load(f)
        cls.cache = {}

    def compile(self, h, value=None):
        if (h, value) in self.cache:
            return self.cache[(h, value)]
        name = f'{h}-s5-r0.bin'
        r = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                            f'--root-views={self.rv[name]}', '--print-selected', f'--tag={h[8:]}'],
                           env=clean_env(APPLE_AGX_SCHED_ROW=None, APPLE_AGX_VEC_LICM=None,
                                         APPLE_AGX_STORE_NOWAIT=value),
                           capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-400:])
        cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        main = r.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        total, store_only = waits(main)
        out = dict(instrs=int(f('instrs')), code=int(f('code')), gprs=int(f('gprs')), threads=int(f('threads')),
                   spills=int(f('spills')), fnv=f('binary-fnv'), waits=total, store_waits=store_only)
        self.cache[(h, value)] = out
        return out

    def test_off_is_the_default_compile(self):
        for h in LOOP_KERNELS:
            for value in ('0', '1', '3', '22', 'on'):
                self.assertEqual(self.compile(h, value)['fnv'], self.compile(h)['fnv'], f'{h} APPLE_AGX_STORE_NOWAIT={value}')

    def test_loop_kernels_lose_exactly_their_store_waits(self):
        for h in LOOP_KERNELS:
            with self.subTest(kernel=h):
                off, on = self.compile(h), self.compile(h, '2')
                self.assertEqual(off['store_waits'], 3, 'RED: the stock pass closes device stores with waits')
                self.assertEqual(on['store_waits'], 0)
                self.assertEqual(on['waits'], off['waits'] - 3)
                self.assertEqual(on['instrs'], off['instrs'] - 3)
                self.assertEqual((on['threads'], on['gprs'], on['spills']), (off['threads'], off['gprs'], off['spills']))

    def test_switch_on_costs_nothing_and_changes_the_recorded_set(self):
        changed = {}
        for name in sorted(self.rv):
            h = name[:16]
            with self.subTest(capture=name):
                off, on = self.compile(h), self.compile(h, '2')
                self.assertLessEqual(on['instrs'], off['instrs'])
                self.assertEqual(off['instrs'] - on['instrs'], off['waits'] - on['waits'])
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertLessEqual(on['gprs'], off['gprs'])
                self.assertLessEqual(on['spills'], off['spills'])
                if on['fnv'] != off['fnv']:
                    changed[h] = [on['instrs'], on['code'], on['threads'], on['gprs'], on['fnv']]
        self.assertEqual(changed, self.pin['on'])


if __name__ == '__main__':
    unittest.main()
