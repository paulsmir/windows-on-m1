"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
DISCARD-MASKED (gap review 2026-12-04; APPLE_AGX_DISCARD_MASKED=1 exactly, default OFF;
mesa/scripts/native-asahi-latency-schedule.py, projection of agx_opt_register_cache.c):
upstream marks a last-use source "discard" only in blocks without masked execution, so our kernels carry no discard
hint inside ifs and loops. The switch adds the mark in masked blocks when the register is in the live-in set of no
block laid out later and of no loop header (dead for parked threads too). This test fails if:
- the rule loses its guard (a discard in a masked block without the parked-thread check), the unmasked rule changes,
  or the table of parked-thread registers is not built from later blocks and loop headers;
- with the switch unset or any value but exactly "1" a kernel is not the default compile;
- with the switch on a kernel changes anything but hint bits: instruction count, code bytes, threads, half-registers
  or spills (the pass runs after register allocation and must only set bits).
Value 3 is the edge rule (the targets of the three kinds of edge a parked thread can be waiting on); the test pins
its three conditions, its fallback to value 1's table on a layout it does not assume, and bits-only on all kernels.
NOT covered here: that every mark of value 1 is a mark of value 3 and every mark of value 3 one of value 2 (needs
the reference disassembler; measured in the sweep recorded with the patch); that the marks are correct on hardware, and a compiler-level then/else case (the pass has no
host harness of its own; the rule is checked on its source text and on whole kernels).
"""
from pathlib import Path
import json
import os
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-latency-schedule.py'
KERNELS = ('97ae4b027aa43c6c', 'a8260e4297efffb3', '806ee7b1bdb1944a')


class DiscardMaskedRule(unittest.TestCase):
    def test_rule_text(self):
        module = load(SCRIPT, 'discard_masked_script')
        self.assertIn('src/asahi/compiler/agx_opt_register_cache.c', module.FILES)
        rule = module.DISCARD_RULE
        self.assertIn('lu && (!block->divergent ||', rule)
        self.assertIn('(windows_parked &&', rule)
        self.assertIn('!agx_win32_parked_live(', rule)
        self.assertIn('&windows_parked[block->index * windows_words], reg,', rule)
        head = module.DISCARD_HEAD
        self.assertIn("mode = env && env[0] == '1' && !env[1] ? 1 : 0;", head)
        # value 2, the naive rule, exists only inside the diagnostic build guard
        guard = head[head.index('#ifdef APPLE_AGX_DIAG_DISCARD_NAIVE'):]
        guard = guard[:guard.index('#endif')]
        self.assertNotIn('APPLE_AGX_D3D12_SHADER_REPLACE_BUILD', head)
        self.assertIn('fputs("measure-d3d12-discard-naive 1", stderr);', guard)
        self.assertEqual(head.count('measure-d3d12-discard-naive 1'), 1)
        self.assertIn("if (env && env[0] == '2' && !env[1])", guard)
        self.assertIn('mode = 2;', guard)
        self.assertEqual(head.count('mode = 2;'), 1)
        self.assertIn('if (windows_mode == 1 || windows_mode == 3)', head)
        # value 3, the edge rule: exactly "3", no define; a refused layout falls back to value 1's table
        self.assertIn("if (env && env[0] == '3' && !env[1])\n         mode = 3;", head)
        self.assertLess(head.index('mode = 3;'), head.index('#ifdef APPLE_AGX_DIAG_DISCARD_NAIVE'))
        self.assertIn('windows_parked && windows_mode == 3 &&\n      agx_win32_parked_edges(ctx, windows_parked, windows_words);', head)
        self.assertIn('if (windows_parked && !windows_edges) {', head)
        edges = head[head.index('agx_win32_named_jump(const agx_instr *I)'):head.index('void\nagx_opt_register_cache')]
        # edges = successor lists plus every jump an instruction names
        ops = ('BREAK', 'BREAK_IF_ICMP', 'BREAK_IF_FCMP', 'JMP_EXEC_ANY', 'JMP_EXEC_NONE', 'JMP_EXEC_NONE_AFTER',
               'IF_ICMP', 'IF_FCMP', 'ELSE_ICMP', 'ELSE_FCMP', 'WHILE_ICMP', 'WHILE_FCMP')
        for op in ops:
            self.assertRegex(edges, rf'I->op == AGX_OPCODE_{op}\b')
        # the list is every opcode of the pinned compiler that carries a target immediate
        opcodes = (Path(os.environ.get('AGX_LOCAL_TREE', '/nonexistent')) /
                   'reference/mesa/src/asahi/compiler/agx_opcodes.py')
        if opcodes.exists():
            text = opcodes.read_text()
            uses = [l for l in text.splitlines() if 'TARGET' in l and 'immediate(' not in l]
            # four declarations carry a target: jmp_exec_{any,none,none_after}; {if,else,while}_{i,f}cmp; break;
            # break_if_{i,f}cmp = the twelve opcodes listed. A fifth declaration must be added to the jump list.
            self.assertEqual(len(uses), 4, uses)
            self.assertIn('[("any", 0xC000), ("none", 0xC020), ("none_after", 0xC020)]', text)
            self.assertIn('[("if", 0), ("else", 1), ("while", 2)]', text)
            self.assertIn('op("break", _, dests = 0, imms = [NEST, TARGET]', text)
        self.assertIn('to[nr_edges++] = pos[I->target->index] + 1;', edges)
        # if / else / while: the field is skipped only when unset or self-pointing; any other jump without a target refuses
        self.assertIn('if (agx_win32_structured(I) && (!I->target || I->target == s))\n            continue;\n         if (!I->target) {\n            ok = false;', edges)
        self.assertIn('to[nr_edges++] = pos[t->index];', edges)
        self.assertIn('to[nr_edges++] = pos[I->target->index];', edges)
        # the three kinds of edge a parked thread can be waiting on, and nothing else
        self.assertIn('if (from[e] < at && to[e] > at)\n            waits = true; /* (1) */', edges)
        self.assertIn('else if (from[e] < at && to[e] <= from[e])\n            waits = at <= last[to[e]]; /* (2) */', edges)
        # (3) in its general form: source and block in one loop, target outside it on EITHER side, wherever the source lies
        self.assertIn('waits = by_pos[h]->loop_header && at <= last[h] &&\n                    h <= from[e] && from[e] <= last[h] &&\n                    (to[e] < h || to[e] > last[h]);', edges)
        self.assertEqual(edges.count('waits = '), 4)
        self.assertIn('set[w] |= by_pos[to[e]]->reg_live_in[w];', edges)
        # layout the rule assumes; a refused layout is loud (marker + assert) and falls back, never looser
        self.assertIn('if (!by_pos[to[e]]->loop_header)\n         ok = false;', edges)
        self.assertIn('if (by_pos[g]->loop_header && last[g] > last[h])\n            ok = false;', edges)
        self.assertIn('if ((from[e] < h || from[e] > last[h]) && to[e] > h && to[e] <= last[h])\n            ok = false;', edges)
        self.assertIn('fputs("measure-d3d12-discard-edge-refused 1", stderr);', edges)
        self.assertIn('assert(ok && "DISCARD-MASKED 3: layout the edge rule does not assume");', edges)
        self.assertIn('return ok;', edges)
        # parked-thread registers: loop headers first, then every block laid out later (reverse walk, copy before or)
        self.assertLess(head.index('if (b->loop_header)'), head.index('agx_foreach_block_rev(ctx, b) {'))
        walk = head[head.index('agx_foreach_block_rev(ctx, b) {'):]
        self.assertLess(walk.index('memcpy(&windows_parked[b->index * windows_words], acc, sizeof(acc));'),
                        walk.index('BITSET_OR(acc, acc, b->reg_live_in);'))
        self.assertIn('free(windows_parked);', module.DISCARD_TAIL)


class DiscardMaskedCompile(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='discard-masked-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'discard_masked_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        if not (ROOT_VIEWS.exists() and CAPS.exists()):
            raise unittest.SkipTest('GravityMark captures or root views missing')
        with open(ROOT_VIEWS) as f:
            cls.rv = json.load(f)['root_views']
        cls.cache = {}

    def compile(self, h, value=None):
        if (h, value) not in self.cache:
            name = f'{h}-s5-r0.bin'
            r = subprocess.run([str(self.binary), str(CAPS / name), '--production', '--soft-fault-loads',
                                f'--root-views={self.rv[name]}', f'--tag={h[8:]}'],
                               env=clean_env(APPLE_AGX_DISCARD_MASKED=value), capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr[-400:])
            cost = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
            f = lambda k: re.search(rf'\b{k} (\S+)', cost).group(1)
            self.cache[(h, value)] = dict(shape=(int(f('instrs')), int(f('code')), int(f('threads')), int(f('gprs')),
                                                 int(f('spills'))), fnv=f('binary-fnv'))
        return self.cache[(h, value)]

    def test_off_is_the_default_compile(self):
        for h in KERNELS:
            for value in ('0', '2', '11', 'on'):
                self.assertEqual(self.compile(h, value)['fnv'], self.compile(h)['fnv'], f'{h} value {value}')

    def test_on_changes_hint_bits_only(self):
        changed = 0
        for name in sorted(self.rv):
            h = name[:16]
            with self.subTest(capture=name):
                off, on = self.compile(h), self.compile(h, '1')
                self.assertEqual(on['shape'], off['shape'])
                changed += on['fnv'] != off['fnv']
        self.assertGreater(changed, 60)
        for h in KERNELS:
            self.assertNotEqual(self.compile(h, '1')['fnv'], self.compile(h)['fnv'], h)

    def test_edge_rule_changes_hint_bits_only(self):
        changed = 0
        for name in sorted(self.rv):
            h = name[:16]
            with self.subTest(capture=name):
                off, on = self.compile(h), self.compile(h, '3')
                self.assertEqual(on['shape'], off['shape'])
                changed += on['fnv'] != off['fnv']
        self.assertGreater(changed, 60)
        for h in KERNELS:
            self.assertNotEqual(self.compile(h, '3')['fnv'], self.compile(h)['fnv'], h)
            self.assertNotEqual(self.compile(h, '3')['fnv'], self.compile(h, '1')['fnv'], h)


if __name__ == '__main__':
    unittest.main()
