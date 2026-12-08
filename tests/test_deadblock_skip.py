"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
DEADBLOCK (EXP3151, DEADBLOCK_COSTS BUILD): upstream agx_opt_jmp_none inserts a jmp_exec_none after an if / else
only when the skipped code costs >= COST_JMP (19) x 2 = 38. Our traversal (97ae4b027aa43c6c) therefore skips only the
first two of each chain of plane tests: 4 of its 13 in-loop plane tests have a jump; Apple's m183 skips all 15 of its
own. A block whose lanes are all inactive still issues when no jump skips it, and re-targeting the 16 skips Apple has
and we lack made m183 0.0903 ms per frame slower (d16, CI [0.0864, 0.0943]). The projection
(native-asahi-latency-schedule.py, FILES entry agx_opt_jmp_none.c) prices if / else sites at
AGX_WIN32_DEADBLOCK_COST_JMP (2) x 2 = 4. The test fails if:
- the projection is not registered, leaves the upstream price in place, or lacks the kill switches
  APPLE_AGX_DEADBLOCK_SKIP=0 / APPLE_AGX_LATENCY_SCHED=0, or changes the break sites' price;
- with APPLE_AGX_DEADBLOCK_SKIP=0 the traversal is not the c7cac03a6 standing compile (binary FNV, instruction
  count), or APPLE_AGX_LATENCY_SCHED=0 depends on the new switch;
- by default an in-loop if / else whose block holds four or more instructions has no jump, or a plane test lacks one;
- the default differs from the =0 compile in anything but the inserted jumps (the opcode sequence without jumps,
  registers, threads, spills, scratch, and an instruction count that grows by exactly the number of jumps added);
- the listing checks accept a planted changed instruction or a planted missing jump.
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, SCRIPT, load, local
from test_d3d12_shared_load_cse import CAPS

TRAVERSAL = '97ae4b027aa43c6c-s5-r0.bin'
TRAVERSAL_VIEWS = '7f,3'
# the c7cac03a6 standing compile of the traversal (fixture, no APPLE_AGX_* switch; = the EXP3113 receipts' 1118 / 8026)
STANDING = {'fnv': '91b74ac6', 'instrs': 1118, 'code': 8026}
PLANE_TEST = re.compile(r'^if\s+r\d+, r\d+\.neg, 1, fgte$')
LINE = re.compile(r'^\s*([0-9a-f]+):\s+[0-9a-f]+\s+(\S+)\s*(.*)$')


def listing(text):
    """[(offset, op, args)] of the main function printed by --print-selected."""
    body = text.split('SELECTED MAIN BEGIN', 1)[1].split('SELECTED MAIN END', 1)[0]
    rows = []
    for line in body.splitlines():
        m = LINE.match(line)
        if m:
            rows.append((int(m.group(1), 16), m.group(2), m.group(3).strip()))
    return rows


def loop_sites(rows):
    """Per if / else inside the loop (jmp_any target .. jmp_any): (index, site text, skipped, block instructions).
    The block runs from the site to its else at the same depth or the pop_exec that leaves it; jumps do not count."""
    back = [i for i, r in enumerate(rows) if r[1] == 'jmp_any']
    assert len(back) == 1, back
    end = back[0]
    start = next(i for i, r in enumerate(rows) if r[0] == rows[end][0] + int(rows[end][2]))
    sites = []
    for i in range(start, end):
        if rows[i][1] not in ('if', 'else'):
            continue
        depth, size = 1, 0
        for j in range(i + 1, len(rows)):
            op, args = rows[j][1], rows[j][2]
            if op == 'jmp_none':
                continue
            if op == 'if':
                depth += 1
            elif op == 'else' and depth == 1:
                break
            elif op == 'pop_exec':
                depth -= int(args.split()[-1])
                if depth <= 0:
                    break
            size += 1
        skipped = i + 1 < len(rows) and rows[i + 1][1] == 'jmp_none'
        sites.append((i, f'{rows[i][1]} {rows[i][2]}', skipped, size))
    return sites


def without_jumps(rows):
    """The instruction sequence with every jmp_none removed and branch offsets dropped (they move with the code)."""
    return [(op, '' if op == 'jmp_any' else args) for _, op, args in rows if op != 'jmp_none']


def cost(text):
    line = next(l for l in text.splitlines() if l.startswith('COST '))
    f = line.split()
    return {k: f[f.index(k) + 1] for k in ('instrs', 'gprs', 'threads', 'spills', 'fills', 'scratch', 'code',
                                            'binary-fnv')}


class Projection(unittest.TestCase):
    def setUp(self):
        self.module = load(SCRIPT, 'latency_deadblock')
        mesa = local('reference', 'mesa')
        if not mesa:
            self.skipTest('host Mesa source not available')
        self.upstream = (mesa / 'src/asahi/compiler/agx_opt_jmp_none.c').read_text()

    def test_registered_with_kill_switches(self):
        projected = self.module.FILES['src/asahi/compiler/agx_opt_jmp_none.c'](self.upstream)
        self.assertNotIn('if (cost_instructions < COST_JMP * inverse_probability)', projected)
        self.assertIn('if (cost_instructions < cost_jmp * inverse_probability)', projected)
        self.assertIn('getenv("APPLE_AGX_DEADBLOCK_SKIP")', projected)
        self.assertIn('getenv("APPLE_AGX_LATENCY_SCHED")', projected)
        self.assertIn('#define AGX_WIN32_DEADBLOCK_COST_JMP (2)', projected)
        self.assertIn('#define COST_JMP (19)', projected)
        # the break sites keep the upstream price
        self.assertIn('from_I->op != AGX_OPCODE_BREAK_IF_ICMP', projected)
        self.assertIn('from_I->op != AGX_OPCODE_BREAK_IF_FCMP', projected)
        self.assertIn('try_insert_jmp(ctx, blk, first_, target, true, 10);', projected)

    def test_projection_is_not_reapplied(self):
        projected = self.module.FILES['src/asahi/compiler/agx_opt_jmp_none.c'](self.upstream)
        with self.assertRaises(RuntimeError):
            self.module.FILES['src/asahi/compiler/agx_opt_jmp_none.c'](projected)


class Traversal(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not (CAPS / TRAVERSAL).exists():
            raise unittest.SkipTest('traversal capture not available')
        sys.path.insert(0, str(ROOT / 'tools'))
        import agx_shader_cost
        cls.tmp = tempfile.TemporaryDirectory(prefix='deadblock-')
        cls.binary = agx_shader_cost.build(cls.tmp.name)
        if not cls.binary:
            cls.tmp.cleanup()
            raise unittest.SkipTest('host trees not available')
        cls.runs = {}

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_trav(self, **switches):
        key = tuple(sorted(switches.items()))
        if key not in self.runs:
            env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_') and k != 'AGX_MESA_DEBUG'}
            env.update(switches)
            r = subprocess.run([str(self.binary), str(CAPS / TRAVERSAL), '--production', '--soft-fault-loads',
                                f'--root-views={TRAVERSAL_VIEWS}', '--print-selected'],
                               env=env, capture_output=True, text=True, timeout=300)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            self.runs[key] = r.stdout
        return self.runs[key]

    def plane_tests(self, rows):
        sites = [s for s in loop_sites(rows) if PLANE_TEST.match(s[1])]
        self.assertEqual(len(sites), 13, sites)
        return sites

    def test_kill_switch_is_the_standing_compile(self):
        text = self.run_trav(APPLE_AGX_DEADBLOCK_SKIP='0')
        off = cost(text)
        self.assertEqual((off['binary-fnv'], int(off['instrs']), int(off['code'])),
                         (STANDING['fnv'], STANDING['instrs'], STANDING['code']))
        self.assertEqual(sum(s[2] for s in self.plane_tests(listing(text))), 4)

    def test_pinned_compiler_ignores_the_new_switch(self):
        a = cost(self.run_trav(APPLE_AGX_LATENCY_SCHED='0'))
        b = cost(self.run_trav(APPLE_AGX_LATENCY_SCHED='0', APPLE_AGX_DEADBLOCK_SKIP='0'))
        self.assertEqual(a['binary-fnv'], b['binary-fnv'])

    def test_default_skips_every_dead_block(self):
        rows = listing(self.run_trav())
        self.assertEqual([s for s in self.plane_tests(rows) if not s[2]], [])
        self.assertEqual([s for s in loop_sites(rows) if s[3] >= 4 and not s[2]], [])

    def test_default_differs_only_by_inserted_jumps(self):
        on_text, off_text = self.run_trav(), self.run_trav(APPLE_AGX_DEADBLOCK_SKIP='0')
        on, off = listing(on_text), listing(off_text)
        self.assertEqual(without_jumps(on), without_jumps(off))
        added = sum(r[1] == 'jmp_none' for r in on) - sum(r[1] == 'jmp_none' for r in off)
        self.assertGreaterEqual(added, 9)
        a, b = cost(on_text), cost(off_text)
        for k in ('gprs', 'threads', 'spills', 'fills', 'scratch'):
            self.assertEqual(a[k], b[k], k)
        self.assertEqual(int(a['instrs']) - int(b['instrs']), added)

    def test_planted_listings_fail(self):
        on, off = listing(self.run_trav()), listing(self.run_trav(APPLE_AGX_DEADBLOCK_SKIP='0'))
        k = next(i for i, r in enumerate(on) if r[1] not in ('jmp_none', 'jmp_any', 'if', 'else', 'pop_exec'))
        changed = list(on)
        changed[k] = (on[k][0], on[k][1], on[k][2] + ', planted')
        self.assertNotEqual(without_jumps(changed), without_jumps(off))
        last = self.plane_tests(on)[-1][0]
        self.assertEqual(on[last + 1][1], 'jmp_none')
        missing = on[:last + 1] + on[last + 2:]
        self.assertTrue([s for s in self.plane_tests(missing) if not s[2]])


if __name__ == '__main__':
    unittest.main()
