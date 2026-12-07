"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
LAYER-LICM (gap review 2026-12-04; default ON since EXP3137 KIT-COMBO3 KEEP, APPLE_AGX_LAYER_LICM=0 exactly disables it;
under the per-function keep rule of agx_win32_compile_function; mesa/scripts/native-asahi-latency-schedule.py; v2
without VECLICM, promotion line gpu/promo-3065 = 3061 ed5bf33f5 + ONE-LAUNCH + LAYER-LICM, no C-ROW per block):
GravityMark's lighting kernel (806ee7b1bdb1944a, job C4) and planet shader sample an array texture inside their
innermost shadow loops. The texture lowering emits the array layer's round-to-even, clamp at zero, convert, clamp at
the layer count and 16-bit split beside every sample, on a layer coordinate that does not change inside the loop:
about five loop-invariant instructions in every iteration of sixteen loops, where Apple's compile of the same loops has
one to two. With the switch on the keep rule tries two forms in a fixed order (the clamp is moved, never dropped; NIR
is not changed): the shared head - the round, max with zero and convert of one coordinate built once at the end of the
block that defines the coordinate, the per-texture clamp staying at each sample - and, if that is not kept, every chain
whole at the end of the block before its innermost loop. The lighting kernel keeps the second form (the first costs
it the 512-thread step: 207 -> 215 half-registers); the planet shader keeps the first (measured with the fixture's
fragment production lift, which is not part of this tree, so that shader is not pinned here). The test fails if:
- with the switch exactly "0", any of the 82 GravityMark compute compiles differs from the recorded compile
  (tests/data/layer_licm_fnv.json "off" = the 3061 standing compile, tests/data/crow_promoted_fnv.json); unset or any
  other value is the switch on;
- with the switch on the lighting kernel keeps more than 2 loop-invariant instructions per innermost loop body on
  average, or its mean innermost body does not shrink by at least 3 instructions, or it loses threads (512), gains
  half-registers (207) or spills;
- with the switch on any of the 82 loses threads or gains half-registers or spills, or the set of kernels it changes
  or any of their binaries differs from the recorded one ("on": instructions, code bytes, threads, half-registers,
  binary hash; the kit checks guest receipts against the same values).
"""
from pathlib import Path
import json
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

PIN = ROOT / 'tests/data/layer_licm_fnv.json'
C4 = '806ee7b1bdb1944a'
LINE = re.compile(r'\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)')
REG = re.compile(r'\br(\d+)([lh]?)')
IMPURE = ('wait', 'smp', 'texture', 'load', 'store', 'while', 'jmp', 'if', 'else', 'pop', 'push', 'lstore', 'lload',
          'atomic', 'barrier')


def halves(token):
    out = set()
    for m in REG.finditer(token):
        n = int(m.group(1))
        out |= {(n, m.group(2))} if m.group(2) else {(n, 'l'), (n, 'h')}
    return out


def inner_bodies(main):
    """The instruction lists of the innermost loops (bodies of backward jumps that contain no other loop)."""
    rows = [(int(m.group(1), 16), m.group(2), m.group(3)) for m in map(LINE.match, main.splitlines()) if m]
    addr = {r[0] for r in rows}
    loops = []
    for i, (a, op, args) in enumerate(rows):
        if op != 'jmp_any':
            continue
        for base in (a, rows[i + 1][0] if i + 1 < len(rows) else a):
            target = base + int(args.split()[0])
            if target in addr and target < a:
                loops.append((target, a))
                break
    return [[r for r in rows if t <= r[0] <= a] for t, a in loops
            if not any(t <= t2 and a2 <= a and (t2, a2) != (t, a) for t2, a2 in loops)]


def invariant(body):
    """Instructions of a straight-line loop body whose operands are all defined outside the body or by other such
    instructions (reaching definitions; a register written later in the body is loop-carried)."""
    ins = []
    for _, op, args in body:
        parts = [p.strip() for p in args.split(',')]
        dest = halves(parts[0]) if parts else set()
        srcs = set().union(*(halves(p) for p in parts[1:])) if len(parts) > 1 else set()
        # an immediate load has nothing to depend on and is not counted
        reads = bool(srcs) or any(re.match(r'^u\d', q) for q in parts[1:])
        ins.append((op, dest, srcs, bool(dest) and reads and op not in ('ldimm', 'mov_imm') and
                    not op.startswith(IMPURE)))
    written = set().union(*(d for _, d, _, _ in ins)) if ins else set()
    inv, last = set(), {}
    for i, (op, dest, srcs, pure) in enumerate(ins):
        ok = pure
        for h in srcs if ok else ():
            if h in last:
                if last[h] not in inv:
                    ok = False
                    break
            elif h in written:
                ok = False
                break
        if ok:
            inv.add(i)
        for h in dest:
            last[h] = i
    return len(inv)


class InvariantCounter(unittest.TestCase):
    def test_counts_only_what_does_not_depend_on_the_loop(self):
        main = '\n'.join([
            ' 0: 00 mov r9, 0',
            ' 6: 00 rint $r5, r3',          # r3 never written in the loop: invariant
            ' c: 00 f_to_u32 $r5, r5',      # follows it: invariant
            '12: 00 fadd r9, r9, 1.0',      # loop-carried
            '18: 00 fmul $r6, r9, r5',      # depends on r9
            '1e: 00 wait a',
            '20: 00 while r9, r4, 1, ult',
            '26: 00 jmp_any -32'])
        bodies = inner_bodies(main)
        self.assertEqual(len(bodies), 1)
        self.assertEqual(invariant(bodies[0]), 2)


class LayerLicm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='layer-licm-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'layer_licm_shader_cost')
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

    def compile(self, h, layer=None):
        if (h, layer) in self.cache:
            return self.cache[(h, layer)]
        name = f'{h}-s5-r0.bin'
        r = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                            f'--root-views={self.rv[name]}', '--print-selected', f'--tag={h[8:]}'],
                           env=clean_env(APPLE_AGX_SCHED_ROW=None, APPLE_AGX_SCHED_ROW_BLOCK=None, APPLE_AGX_LAYER_LICM=layer),
                           capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-400:])
        cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
        main = r.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
        bodies = inner_bodies(main)
        out = dict(instrs=int(f('instrs')), code=int(f('code')), gprs=int(f('gprs')), threads=int(f('threads')),
                   spills=int(f('spills')), fnv=f('binary-fnv'),
                   body=sum(map(len, bodies)) / max(len(bodies), 1),
                   inv=sum(map(invariant, bodies)) / max(len(bodies), 1))
        self.cache[(h, layer)] = out
        return out

    def test_off_pin_is_the_standing_compile(self):
        """On the promotion line, LAYER-LICM off (=0) is byte-identical to the 3061 standing compile
        (tests/data/crow_promoted_fnv.json), for all 82."""
        standing = json.loads((ROOT / 'tests/data/crow_promoted_fnv.json').read_text())
        self.assertEqual(self.pin['off'], {k[:16]: v for k, v in standing.items()})

    def test_off_is_the_recorded_compile(self):
        for name in sorted(self.rv):
            with self.subTest(capture=name):
                self.assertEqual(self.compile(name[:16], '0')['fnv'], self.pin['off'][name[:16]])
        for value in (None, '1', '2', 'on', '11'):
            self.assertEqual(self.compile(C4, value)['fnv'], self.pin['on'][C4][4], f'APPLE_AGX_LAYER_LICM={value}')

    def test_lighting_kernel_loses_its_loop_invariant_layer_chain(self):
        off, on = self.compile(C4, '0'), self.compile(C4)
        self.assertGreaterEqual(off['inv'], 4.0, 'RED: the standing compile recomputes the layer chain every iteration')
        self.assertLessEqual(on['inv'], 2.0)
        self.assertLessEqual(on['body'], off['body'] - 3.0)
        self.assertEqual(on['threads'], 512)
        self.assertLessEqual(on['gprs'], 207)
        self.assertEqual(on['spills'], 0)

    def test_switch_on_costs_nothing_and_changes_the_recorded_set(self):
        changed = {}
        for name in sorted(self.rv):
            h = name[:16]
            with self.subTest(capture=name):
                off, on = self.compile(h, '0'), self.compile(h)
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertLessEqual(on['gprs'], off['gprs'])
                self.assertLessEqual(on['spills'], off['spills'])
                if on['fnv'] != off['fnv']:
                    changed[h] = [on['instrs'], on['code'], on['threads'], on['gprs'], on['fnv']]
        self.assertEqual(changed, self.pin['on'])


    def compile_fs(self, h, layer=None):
        """A fragment shader of the capture set through the fixture's --fs-backend path (not the production shape)."""
        key = ('fs', h, layer)
        if key not in self.cache:
            r = subprocess.run([str(self.binary), str(CAPS / f'{h}-s4-r0.bin'), '--fs-backend'],
                               env=clean_env(APPLE_AGX_SCHED_ROW=None, APPLE_AGX_SCHED_ROW_BLOCK=None, APPLE_AGX_LAYER_LICM=layer),
                               capture_output=True, text=True, timeout=600)
            self.assertEqual(r.returncode, 0, r.stderr[-400:])
            cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
            f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
            self.cache[key] = dict(instrs=int(f('instrs')), code=int(f('code')), threads=int(f('threads')),
                                   gprs=int(f('gprs')), spills=int(f('spills')), fnv=f('binary-fnv'))
        return self.cache[key]

    def test_fragment_shaders_off_is_the_default_and_on_costs_nothing(self):
        """The invariant on the fragment shaders of the capture set (10 of 11; see fs_note): "0" = the recorded standing
        binary; the default (unset, "1" or "2") never loses threads or gains half-registers or spills, and changes
        exactly the recorded set."""
        changed = {}
        for h, fnv in sorted(self.pin['fs_off'].items()):
            with self.subTest(fragment=h):
                off = self.compile_fs(h, '0')
                self.assertEqual(off['fnv'], fnv)
                on = self.compile_fs(h)
                for value in ('1', '2'):
                    self.assertEqual(self.compile_fs(h, value)['fnv'], on['fnv'], f'APPLE_AGX_LAYER_LICM={value}')
                self.assertGreaterEqual(on['threads'], off['threads'])
                self.assertLessEqual(on['gprs'], off['gprs'])
                self.assertLessEqual(on['spills'], off['spills'])
                if on['fnv'] != off['fnv']:
                    changed[h] = [on['instrs'], on['code'], on['threads'], on['gprs'], on['fnv']]
        self.assertEqual(changed, self.pin['fs_on'])


if __name__ == '__main__':
    unittest.main()
