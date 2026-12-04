"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
PO1 (ruling A, 2026-12-04): agx_opt_promote_constants sorts the promotable constants with qsort and a comparator that
returns 0 for distinct constants of equal priority (use count x inverse size). qsort is not stable and its tie order
belongs to the C runtime, so which constants fit below AGX_NUM_UNIFORMS and which get the low uniforms differed between
the guest (MSVC UCRT) and the offline fixture (host libc): fixture vs hardware receipts 2308298b 2329/16970, 9aa3f9aa
943/6882, e415b41e 884/5960 with every switch off, and 64 of the 82 captured GravityMark compute kernels change binary when
only the tie order changes. The test fails if:
- the projected priority_compare returns 0 for two distinct constants, is not antisymmetric, or is not transitive
  (exhaustive over small sets with equal priorities, sizes 1 / 2 / 4 and distinct values), or does not keep the
  upstream ties under the kill switch APPLE_AGX_LATENCY_SCHED=0 (the pinned compiler);
- the fixture's qsort is not the test shim (tests/agx_test_qsort.c), so the corpus check below would pass vacuously;
- the compile of one of the four tracked kernels (k48, k49, traversal, de951f8f) depends on the qsort tie order, or more
  than PO1_REMAINING of the 82 do (the remaining ones are the NIR sorts nir_opt_reassociate cmp_rank and nir_opt_preamble
  candidate_sort, outside this projection: the count may only fall);
- the fixture's (instrs, code) of the 82 differ from the first hardware receipts of the fixed package (skipped until
  tests/data/promote_order_receipts.json exists).
"""
from pathlib import Path
import json
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, SCRIPT, load, local
from test_d3d12_shared_load_cse import ROOT_VIEWS, CAPS, clean_env

PO1_REMAINING = 9          # kernels whose binary still depends on the tie order through the two NIR sorts (2026-12-04)
RECEIPTS = ROOT / 'tests/data/promote_order_receipts.json'
TRACKED = {'k48': 'a8260e4297efffb3', 'k49': '6cf11e8ab1db88bf', 'traversal': '97ae4b027aa43c6c',
           'de951f8f': 'de951f8f520e6881'}

HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
%(decls)s
int main(void)
{
   static const uint8_t sizes[3] = {1, 2, 4};
   struct constant_info v[24];
   unsigned n = 0;
   /* equal priority 8 for every entry: uses x inverse size = 8 (size 1: 2 uses, size 2: 4 uses, size 4: 8 uses) */
   for (unsigned s = 0; s < 3; ++s)
      for (unsigned k = 0; k < 8; ++k) {
         struct constant_info c = {0};
         c.value = 0x1000u * (k + 1) + 7u * s;
         c.align_16 = sizes[s];
         c.nr_promotable_uses = 8 / (sizes[s] == 1 ? 4 : sizes[s] == 2 ? 2 : 1);
         v[n++] = c;
      }
   unsigned zero = 0, asym = 0, intrans = 0;
   for (unsigned i = 0; i < n; ++i)
      for (unsigned j = 0; j < n; ++j) {
         const struct constant_info *a = &v[i], *b = &v[j];
         int ab = priority_compare(&a, &b), ba = priority_compare(&b, &a);
         if (i != j && ab == 0)
            zero++;
         if ((ab > 0) != (ba < 0) || (ab < 0) != (ba > 0))
            asym++;
         for (unsigned k = 0; k < n; ++k) {
            const struct constant_info *c = &v[k];
            if (ab < 0 && priority_compare(&b, &c) < 0 && priority_compare(&a, &c) >= 0)
               intrans++;
         }
      }
   printf("TOTAL zero=%%u asym=%%u intrans=%%u n=%%u\n", zero, asym, intrans, n);
   return 0;
}
'''


def comparator_source(text):
    """struct constant_info, constant_priority and priority_compare of a (projected) agx_opt_promote_constants.c."""
    return text[text.index('struct constant_info {'):text.index('static void\nrecord_use(')]


class ComparatorIsTotal(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.mesa = local('reference', 'mesa')
        if cls.mesa is None:
            raise unittest.SkipTest('pinned Mesa sources not available')
        cls.module = load(SCRIPT, 'po1_latency_schedule')
        cls.upstream = (cls.mesa / 'src/asahi/compiler/agx_opt_promote_constants.c').read_text()

    def totals(self, text, kill=None):
        with tempfile.TemporaryDirectory(prefix='po1-') as tmp:
            src = Path(tmp) / 'h.c'
            src.write_text(HARNESS % {'decls': comparator_source(text)})
            exe = Path(tmp) / 'h'
            r = subprocess.run(['cc', '-std=c11', '-w', str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            out = subprocess.run([str(exe)], capture_output=True, text=True, check=True,
                                 env=clean_env(APPLE_AGX_LATENCY_SCHED=kill)).stdout
        return dict(kv.split('=') for kv in out.split()[1:])

    def test_upstream_comparator_has_ties(self):
        # the defect this projection fixes (guards the harness: it must see the upstream ties)
        self.assertNotEqual(self.totals(self.upstream)['zero'], '0')

    def test_projected_comparator_is_a_total_order(self):
        projected = self.module.FILES['src/asahi/compiler/agx_opt_promote_constants.c'](self.upstream)
        t = self.totals(projected)
        self.assertEqual((t['zero'], t['asym'], t['intrans'], t['n']), ('0', '0', '0', '24'), t)

    def test_kill_switch_keeps_the_pinned_ties(self):
        # APPLE_AGX_LATENCY_SCHED=0 restores the pinned compiler (test_d3d12_latency_schedule kill-switch contract)
        projected = self.module.FILES['src/asahi/compiler/agx_opt_promote_constants.c'](self.upstream)
        self.assertEqual(self.totals(projected, kill='0'), self.totals(self.upstream))
        self.assertEqual(self.totals(projected, kill='16')['zero'], '0')

    def test_priority_still_decides_first(self):
        projected = self.module.FILES['src/asahi/compiler/agx_opt_promote_constants.c'](self.upstream)
        body = projected[projected.index('priority_compare('):]
        body = body[:body.index('\n}\n')]
        self.assertLess(body.index('return pb - pa;'), body.index('align_16'))


@unittest.skipUnless(ROOT_VIEWS.exists() and CAPS.exists(), 'GravityMark captures or root views missing')
class TieOrderCorpus(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='promote-order-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'po1_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.rv = json.load(open(ROOT_VIEWS))['root_views']
        cls.caps = sorted(c.name[:16] for c in CAPS.glob('*-s5-r0.bin') if c.name in cls.rv)

    def compile(self, h, mode=None):
        args = [str(CAPS / f'{h}-s5-r0.bin'), '--production', f'--root-views={self.rv[f"{h}-s5-r0.bin"]}',
                '--soft-fault-loads', f'--tag={h[8:]}']
        r = subprocess.run([str(self.binary), *args], env=clean_env(AGX_TEST_QSORT=mode), capture_output=True, text=True,
                           timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        w = next(l for l in r.stdout.splitlines() if l.startswith('COST ')).split()
        return {k: w[w.index(k) + 1] for k in ('instrs', 'code', 'binary-fnv')}

    def test_shim_reaches_the_compiler(self):
        out = lambda mode: subprocess.run([str(self.binary), '--qsort-selftest'], env=clean_env(AGX_TEST_QSORT=mode),
                                          capture_output=True, text=True, check=True).stdout.strip()
        self.assertEqual(out('stable'), 'QSORT_SELFTEST 1a 1b 1c 2e 3d')
        self.assertEqual(out('reverse'), 'QSORT_SELFTEST 1c 1b 1a 2e 3d')

    def test_tie_order_does_not_change_the_tracked_compiles(self):
        self.assertEqual(len(self.caps), 82)
        moved = [h for h in self.caps if self.compile(h, 'stable')['binary-fnv'] != self.compile(h, 'reverse')['binary-fnv']]
        for name, h in TRACKED.items():
            with self.subTest(kernel=name):
                self.assertNotIn(h, moved)
        self.assertLessEqual(len(moved), PO1_REMAINING, [h[8:] for h in moved])

    @unittest.skipUnless(RECEIPTS.exists(), 'reference receipts come from the first fixed-package run')
    def test_fixture_equals_hardware_receipts(self):
        ref = json.load(open(RECEIPTS))['receipts']
        self.assertEqual(sorted(ref), self.caps)
        for h in self.caps:
            with self.subTest(kernel=h[8:]):
                c = self.compile(h)
                self.assertEqual([int(c['instrs']), int(c['code'])], ref[h])


if __name__ == '__main__':
    unittest.main()
