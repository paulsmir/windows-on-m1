"""SHARED-INDEX (APPLE_AGX_SHARED_INDEX=1 on, 0 off): the constant of a threadgroup address goes into the instruction.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a miscompile: random compute shaders and hand-written addresses are run by a NIR interpreter with 8 invocations before and
  after the pass. Caught: a constant that is lost or counted twice, one taken out of a sum that wraps, one that is no
  multiple of the accessed word;
- a wrong instruction: whole workgroups of the compiled kernels are run from the final bytes (tools/agx_group_run.py), with
  and without the switch. Caught: an index in bytes instead of elements, an index without its step;
- "1" or "0" is not obeyed, or an unset or other word is not the default the source declares; or a captured kernel
  changes with the switch off;
- a captured kernel needs more registers, waits or spills, loses threads, or gets longer by more than a register shuffle.
Each planted fault removes one condition or one step and must be seen.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest

import test_early_break
from test_d3d12_shared_load_cse import CAPS, INDEX_KILL, ROOT_VIEWS, clean_env
from test_dxbc_to_nir import switch_default
from test_tg_narrow_variants import KERNEL, MEMORY, PATHS, UNIFORMS

NAME = 'APPLE_AGX_SHARED_INDEX'
SCRIPT = 'drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py'
# hand-written case: the largest index in bytes the pass may leave
CASES = {'field': 64, 'two-sums': 100, 'half-words': 6, 'bound-by-if': 32, 'constant': 0, 'no-bound': 0, 'wraps': 0, 'minus': 0,
         'not-an-element': 0, 'part-an-element': 8, 'sum-in-16-bits': 48, '16-bit-wraps': 0}
# fault: (text of the pass, its replacement)
FAULTS = {
    'bound not asked': ('(uint64_t)agx_win32_sn_range(sn, s, intr->instr.block, 8) + k > UINT16_MAX)', 'false)'),
    'only the last constant': ('      sum += k;\n', '      sum = k;\n'),
    'part of an element': ('      if (!(sum % bytes)) {', '      if (true) {'),
    'sum not taken apart': ('         best = s;\n         index = sum;', '         index = sum;'),
}
CODE_FAULTS = {
    'index in bytes': ('index = agx_immediate(nir_intrinsic_base(instr) / (%s / 8));', 'index = agx_immediate(nir_intrinsic_base(instr) / MAX2(%s / 32, 1));'),
    'index without its step': ('         raw |= BITFIELD64_BIT(40);\n', '         ;\n'),
}


def part(binary, capture, views, value):
    """The compiled kernel as a version 2 file (agx_win32_shader_replace.h), and the uniforms the driver loads"""
    with tempfile.TemporaryDirectory(prefix='shared-index-') as d:
        run = subprocess.run([str(binary), str(capture), '--production', '--soft-fault-loads', '--print-part', f'--emit-part={d}/part',
                              f'--root-views={views}'], env=clean_env(**{NAME: value, **ALL_ON}), capture_output=True, text=True,
                             timeout=300, check=True)
        code = Path(d, 'part').read_bytes()
    rows = run.stdout.splitlines()
    p = {k: int(v) for k, v in re.findall(r'(\w+) (\d+)', next(l for l in rows if l.startswith('PART ')))}
    head = struct.pack('<4s15I', b'AGXR', 2, p['preamble_offset'], p['main_offset'], p['nr_gprs'], p['nr_preamble_gprs'], p['push_count'],
                       len(code), p['main_size'], p['scratch'], p['preamble_scratch'], p['rodata_base'], p['rodata_offset'],
                       p['rodata_size_16'], p['texture_states'] | p['sampler_states'] << 16, 0)
    return head + code, [l for l in rows if l.startswith('PUSH ')]


# the package defaults (every switch unset), not the pre-promotion standing of clean_env; the switches of INDEX_KILL stay
# off unless a test names them
ALL_ON = {k: None for k in clean_env() if k.startswith('APPLE_AGX') and k not in INDEX_KILL}


class SharedIndex(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        test_early_break.EarlyBreak.setUpClass.__func__(cls)

    build = classmethod(test_early_break.EarlyBreak.build.__func__)

    def selftest(self, binary, value, *first):
        run = subprocess.run([str(binary), '--selftest-shared-index', *first], env=clean_env(**{NAME: value}),
                             capture_output=True, text=True, timeout=300)
        rows = [l.split() for l in run.stdout.splitlines()]
        cases = {r[1]: (int(r[2]), r[3]) for r in rows if r[0] == 'INDEXCASE'}
        last = [r for r in rows if r[:2] == ['SHAREDINDEX', 'seeds']]
        return run.returncode, cases, dict(zip(last[0][1::2], map(int, last[0][2::2]))) if last else {}

    def test_results_do_not_change(self):
        code, cases, seeds = self.selftest(self.binary, '1')
        self.assertEqual((code, cases), (0, {n: (k, 'same') for n, k in CASES.items()}))
        self.assertGreater(seeds['changed'], 1000)
        self.assertEqual((seeds['wrong'], seeds['broken']), (0, 0))

    def test_other_words_are_the_declared_default(self):
        off, on = self.selftest(self.binary, '0'), self.selftest(self.binary, '1')
        self.assertEqual((off[0], off[2]['changed'], off[2]['wrong']), (0, 0, 0))
        self.assertEqual(off[1], {n: (0, 'same') for n in CASES})
        self.assertGreater(on[2]['changed'], 0)
        default = on if switch_default(SCRIPT, NAME) else off
        for value in (None, '', '2', '11', '1 ', '00', 'true'):
            with self.subTest(value=value):
                self.assertEqual(self.selftest(self.binary, value), default)

    def test_planted_faults_are_seen(self):
        for name, fault in FAULTS.items():
            with self.subTest(fault=name):
                code, cases, seeds = self.selftest(self.build(re.sub(r'\W', '-', name), fault), '1', 'first')
                # an index that is no whole element is the instruction's fault, not NIR's: the case has another index
                self.assertTrue(code or seeds['wrong'] or cases != {n: (k, 'same') for n, k in CASES.items()})

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists() and KERNEL.exists() and all(p.exists() for p in PATHS),
                         'GravityMark captures or applegpu missing')
    def test_compiled_kernels_do_the_same(self):
        sys.path[:0] = map(str, PATHS)
        import agx_group_run
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        for tag, shared, uniforms, memory, seeds, simdgroups, reached in RUNS:
            runner = agx_group_run.build(self.tmp.name, simdgroups)
            name = next(n for n in views if tag in n)
            off, push = part(self.binary, CAPS / name, views[name], '0')
            on, push_on = part(self.binary, CAPS / name, views[name], '1')
            self.assertEqual(push, push_on)
            run = lambda new: agx_group_run.compare(runner, off, new, shared, uniforms, memory, seeds=seeds, hits=True)
            with self.subTest(kernel=tag):
                result, why, hits = run(on)
                self.assertEqual((result['stops'], result['wrong']), (0, 0), why)
                self.assertEqual(result['writing'], seeds if simdgroups == 8 else 7)
                indexed = [i for i in agx_group_run.decode(on)[1] if re.match('threadgroup_(load|store)', i.text) and i.bytes[5] & 7]
                self.assertGreater(len(indexed), 4)
                self.assertGreaterEqual(sum(hits[i.off] > 0 for i in indexed), reached)
            if tag != '8b9ae450':
                continue
            for fault, (old, new) in CODE_FAULTS.items():
                with self.subTest(fault=fault):
                    bad, _ = part(self.build(fault.replace(' ', '-'), (old, new)), CAPS / name, views[name], '1')
                    try:
                        result, _, _ = run(bad)
                    except SystemExit:  # a form the runner does not know is not a silent pass
                        continue
                    self.assertTrue(result['stops'] or result['wrong'])

    @unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
    def test_captured_kernels(self):
        views = json.loads(ROOT_VIEWS.read_text())['root_views']
        names = sorted(n for n in views if (CAPS / n).exists())
        self.assertEqual(len(names), 82)

        # the compiler without the call of the pass
        without = self.build('without', ('   NIR_PASS(shared_index, nir, agx_win32_shared_index);\n', ''))

        def row(name):
            out = []
            for binary, value in ((without, '0'), (self.binary, '0'), (self.binary, '1')):
                text = subprocess.run([str(binary), str(CAPS / name), '--production', '--soft-fault-loads', '--print-selected',
                                       f'--root-views={views[name]}'], capture_output=True, env=clean_env(**{NAME: value, **ALL_ON}),
                                      text=True, timeout=300, check=True).stdout
                line = next(l for l in text.splitlines() if l.startswith('COST '))
                get = lambda k: re.search(rf'\b{k} (\S+)', line).group(1)
                receipt = re.search(r'^INDEXED (\d+)$', text, re.M)
                out.append({'fnv': get('binary-fnv'), 'indexed': int(receipt.group(1)) if receipt else 0,
                            'waits': len(re.findall(r'^\s*[0-9a-f]+:\s+3800\s+wait', text, re.M)),
                            **{k: int(get(k)) for k in ('instrs', 'gprs', 'threads', 'spills', 'fills', 'scratch')}})
            return name.split('-')[0][8:], *out
        with ThreadPoolExecutor(2) as pool:
            rows = list(pool.map(row, names))
        self.assertEqual([n for n, none, off, _ in rows if none != off or off['indexed']], [])
        self.assertEqual([n for n, _, off, on in rows if (on['indexed'] > 0) != (off['fnv'] != on['fnv'])], [])
        changed = {n: (off, on) for n, _, off, on in rows if off['fnv'] != on['fnv']}
        self.assertEqual(len(changed), 37)
        longer = {n: on['instrs'] - off['instrs'] for n, (off, on) in changed.items() if on['instrs'] >= off['instrs']}
        self.assertEqual(longer, LONGER)
        for name, (off, on) in changed.items():
            with self.subTest(capture=name):
                self.assertGreaterEqual(on['threads'], off['threads'])
                for k in ('gprs', 'waits', 'spills', 'fills', 'scratch'):
                    self.assertLessEqual(on[k], off[k])


words = lambda w: {2 * r + k: v >> 16 * k & 0xffff for r, v in w.items() for k in (0, 1)}
# kernel, threadgroup bytes, uniforms, memory rules, seeds, simdgroups, how many of the indexed accesses must have run.
# The sort kernels: a pass over 100000 keys, with inputs and outputs at different places of their buffers
RUNS = [('7aa43c6c', 548, UNIFORMS, MEMORY, 1500, 4, 21),
        ('ba44473b', 4096, {**words({8: 100000, 9: 0, 10: 4096, 11: 4, 12: 4, 14: 0, 15: 4096}), 26: 1}, [], 100, 8, 9),
        ('8b9ae450', 4224, {**words({12: 16, 14: 100000, 15: 0, 16: 4096, 18: 0, 19: 0, 20: 4096, 21: 4096}), 34: 4}, [], 100, 8, 13),
        ('c78e81b6', 2112, words({12: 16, 13: 100000, 14: 100000}), [], 100, 8, 8)]
LONGER = {'e4d8b786': 3}  # 14 additions fewer, 18 xor more: the allocator swaps registers


if __name__ == '__main__':
    unittest.main()
