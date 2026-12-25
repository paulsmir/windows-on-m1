"""Descriptor ranges a shader indexes at run time (SM 5.1 and later).

Microsoft's rule: ConstantBuffer<T>, ByteAddressBuffer, StructuredBuffer and
every other descriptor array may be indexed at run time at every binding tier
("Dynamic Indexing using HLSL 5.1"); a stage's tables hold at most 14 CBVs
below binding tier 3 and the full heap at tier 3 ("Hardware Tiers").

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With raw SRV slots read as shader buffers (the owner's default) a raw or
  structured SRV range indexed at run time was refused ("dynamically indexed
  shader buffer"): pipeline creation failed for a valid shader.
- That translation must leave every other shader as it is: a single raw SRV
  beside such a range stays a shader buffer.
- An SM 5.1 constant-buffer range (DXBC) was refused at every tier; at tier 3
  one that is unbounded or does not fit the slots must read the heap, never a
  slot of another buffer.
- An unbounded CBV range below tier 3 has no descriptor form to read and is
  refused, never half bound.
- A heap constant buffer is read at every scalar size HLSL has.
- Tier 3 in an interface 0076 process is on request only, and SM 6.6 (whose
  ResourceDescriptorHeap needs it) never without interface 0094 and tier 3:
  a wrong pair of caps lets an application create shaders that are refused.
- The probe's own shaders (agx_d3d12_probe_bindless_cs.h) translate, and what
  they compute is right: the DXBC frontend read register 0 of a raw or
  structured SRV range whatever the index, sized the wrong one, and gave the
  mip count of another texture. Text checks of the translation missed that.
- A shader that declares more registers one by one than the slots and 64 heap
  ranges hold was refused ("heap ranges exhausted"), though a stage may use
  every descriptor of its heap from binding tier 2 on.
- A DXBC shader with more than 64 indexable arrays (x64 and up) was refused;
  D3D bounds only their elements, 4096 with the temporaries.
- A range's kind and stride came from the slot that the immediate part of its
  index names, which may lie before the range: another stride, or a refusal.
- A constant buffer index outside its range reads the range's last register: past
  the slots it took an address that no buffer has.
"""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import unittest

from tests import nir_values
from tests import test_dxil_to_nir as base

DXIL = base.ROOT / 'tests/fixtures/dxil/bindless'
DXBC = base.ROOT / 'tests/fixtures/dxbc'


class BindlessShaders(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        base.DxilToNir.setUpClass.__func__(cls)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_fixture(self, binary, path, *args):
        r = subprocess.run([str(binary), str(path), *args], capture_output=True, text=True, timeout=120)
        self.assertGreaterEqual(r.returncode, 0, r.stderr[-2000:])
        return r.stdout

    def test_raw_srv_ranges_are_indexed_at_run_time(self):
        out = self.run_fixture(self.dxil, DXIL / 'buffer_arrays_cs.dxil', '--srv-ssbo', '--print-final')
        self.assertRegex(out, r'TRANSLATED stage MESA_SHADER_COMPUTE .* textures 9 ssbos 1 ')
        # each register keeps its slot, whose texel-buffer view is bound
        self.assertEqual(re.findall(r'^BINDING kind 1 id \d+ space (\d) reg (\d) slot (\d) flags 0$', out, re.M),
                         [('0', '2', '0'), ('0', '3', '1'), ('0', '4', '2'), ('0', '5', '3'), ('1', '0', '4'),
                          ('1', '1', '5'), ('1', '2', '6'), ('1', '3', '7'), ('1', '4', '8')])
        self.assertRegex(out, r'txf %\d+ \(texture_offset\), %\d+ \(coord\), 4 \(texture\), texture non-uniform, Buf')
        self.assertRegex(out, r'txs %\d+ \(texture_offset\), 0 \(texture\), Buf')
        self.assertNotIn('@load_ssbo', out)

    def test_a_single_raw_srv_beside_a_range_stays_a_shader_buffer(self):
        out = self.run_fixture(self.dxil, DXIL / 'mixed_arrays_cs.dxil', '--srv-ssbo', '--print-final')
        self.assertIn('TRANSLATED', out)
        # t0 is shader buffer 16; the only other shader buffer is u0
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        self.assertEqual({int(constants[b], 16) for b in re.findall(r'@load_ssbo \((%\d+) ', out)}, {16})
        self.assertEqual(sorted(re.findall(r'^BINDING kind 2 id \d+ space 0 reg (\d+) slot \d+ flags 2$', out, re.M)),
                         ['1', '4', '6', '8'])

    def test_a_range_indexed_by_constants_stays_shader_buffers(self):
        # one load of four dwords, not four texel fetches (SRV-1)
        out = self.run_fixture(self.dxil, DXIL / 'static_buffer_array_cs.dxil', '--srv-ssbo', '--print-final')
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        self.assertEqual(sorted(int(constants[b], 16) for b in re.findall(r'32x4 .*@load_ssbo \((%\d+) ', out)), [17, 19])
        self.assertNotIn('txf %', out)

    def test_translation_without_shader_buffers_is_the_same(self):
        # the second translation is the one a process without SRV shader
        # buffers always had
        name = DXIL / 'buffer_arrays_cs.dxil'
        self.assertEqual(self.run_fixture(self.dxil, name, '--srv-ssbo', '--print-final'),
                         self.run_fixture(self.dxil, name, '--print-final'))

    def test_dxbc_constant_buffer_range_in_slots(self):
        for tier in ('--d3d12', '--d3d12-heap', '--d3d12-tier3'):
            out = self.run_fixture(self.dxbc, DXBC / 'cs51cbvrange2.dxbc', tier, '--print-final')
            self.assertIn('TRANSLATED', out, tier)
            self.assertRegex(out, r'num_ubos: 3\b')
            # b1..b3 fill slots 0..2 (the unused b0 is gone): b3, register 2 of it, and a computed slot
            self.assertRegex(out, r'@load_ubo \(%\d+ \(0x2\), %\d+ \(0x20\)\)')
            self.assertRegex(out, r'@load_ubo \(%\d+, %\d+\)')
            self.assertNotIn('txf', out)

    def test_dxbc_constant_buffer_ranges_in_the_heap(self):
        out = self.run_fixture(self.dxbc, DXBC / 'cs51cbvrange.dxbc', '--d3d12-tier3', '--print-final')
        self.assertIn('TRANSLATED', out)
        self.assertIn('BINDING kind 0 id 2 space 1 reg 0 slot 0 flags 2', out)
        self.assertIn('BINDING kind 0 id 3 space 2 reg 2 slot 1 flags 2', out)
        # many[..].a, many[5].b[..], twenty[..].b[2], twenty[19].b[1]
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        rows = re.findall(r'\(uint32\)txf (%\d+).* \(coord\), %\d+ .*\(texture_handle\)', out)
        self.assertEqual(sorted(constants.get(r, 'computed') for r in rows),
                         ['0x00000000', '0x00000002', '0x00000003', 'computed'])
        named = {int(constants[b], 16) for b in re.findall(r'@load_ubo \((%\d+) ', out)}
        self.assertEqual(named, {0, 3, 14})  # Root, three[2] and the heap table

    def test_unbounded_constant_buffer_range_needs_tier_3(self):
        for name in ('cs51cbvrange', 'cs51cbvopen'):
            for tier in ('--d3d12', '--d3d12-heap'):
                self.assertIn('REFUSED', self.run_fixture(self.dxbc, DXBC / f'{name}.dxbc', tier), (name, tier))
            self.assertIn('TRANSLATED', self.run_fixture(self.dxbc, DXBC / f'{name}.dxbc', '--d3d12-tier3'), name)
        self.assertIn('REFUSED status 2 unbounded register range outside the heap (space 1 register 0 ',
                      self.run_fixture(self.dxil, DXIL / 'heap_cbv_types_cs.dxil', '--srv-ssbo'))

    def test_heap_constant_buffer_loads_have_every_scalar_size(self):
        # float16/uint16, float, int64/uint64 and row-major matrices
        out = self.run_fixture(self.dxil, DXIL / 'heap_cbv_types_cs.dxil', '--sm66', '--srv-ssbo', '--print-final')
        self.assertIn('TRANSLATED', out)
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        self.assertEqual({int(constants[b], 16) for b in re.findall(r'@load_ubo \((%\d+) ', out)}, {0, 14})

    def probe_shader(self, name):
        header = (base.ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe_bindless_cs.h').read_text()
        arrays = dict(re.findall(r'g_bindless_(\w+)\[\] = \{(.*?)\};', header, re.S))
        self.assertEqual(list(arrays), ['ranges', 'heapcbv', 'wide', 'direct', 'many', 'arrays', 'ranges_bc', 'heapcbv_bc', 'many_bc',
                                        'arrays_bc'])
        path = Path(self.tmp.name) / name
        path.write_bytes(bytes(int(v, 16) for v in re.findall(r'0x[0-9a-f]{2}', arrays[name])))
        return path

    def test_probe_shaders_translate_at_their_tier(self):
        for name in ('ranges', 'heapcbv', 'wide', 'direct', 'many', 'arrays', 'ranges_bc', 'heapcbv_bc', 'many_bc', 'arrays_bc'):
            path, dxbc = self.probe_shader(name), name.endswith('_bc')
            binary, tier3 = (self.dxbc, ['--d3d12-tier3']) if dxbc else (self.dxil, ['--srv-ssbo', '--sm66'])
            self.assertIn('TRANSLATED', self.run_fixture(binary, path, *tier3), name)
            below = self.run_fixture(binary, path, *(['--d3d12-heap'] if dxbc else ['--srv-ssbo']))
            self.assertIn('TRANSLATED' if name.startswith(('ranges', 'many', 'arrays')) else 'REFUSED', below, name)

    def test_probe_shaders_compute_what_they_say(self):
        # the probe's heap (agx_d3d12_probe_bindless.h): entry k views dwords k << 16 | j, 64 for a constant buffer,
        # and every buffer view has a size of its own
        def view(k):
            length = 64 + 4 * k if k < 4 else 8 * (4 + k) if k < 9 else 64
            return (nir_values.Rows if k > 8 else list)(k << 16 | j for j in range(length))

        def word(k, j):
            return k << 16 | j if j < 64 else 0

        table = {(1, 0): (2, 0), (1, 1): (0, 4), (0, 0): (1, 9), (0, 2): (2, 12), (0, 1): (0, 32)}
        row = lambda k, r: [word(k, 4 * r + c) for c in range(4)]
        want = {
            'ranges': lambda t: ([word(1, t * 4 + c) for c in range(4)] + [word(4 + t % 5, t * 8 + 4 + c) for c in range(4)] +
                                 row(9 + t % 3, t * 3 & 15) + [272, 11, 32, word(t & 3, t)]),
            'heapcbv': lambda t: (row(33 + t, t * 3 & 15) + row(17 + 2 * t, t) +
                                  [a + b for a, b in zip(row(31, 2), row(37, 1))] + row(33 + t, 16 + t)),
            'wide': lambda t: (row(33 + t, t) + [word(33 + t, j) for j in (32, 34, 35, 51)] +
                               [word(33 + t, j) for j in (36 + t % 3 * 4, 37 + t % 3 * 4, 38 + t % 3 * 4, 49)] +
                               row(33 + t, t * 5 & 7)),
            'direct': lambda t: ([word(1 + (t & 1), t * 4 + c) for c in range(4)] +
                                 [word(4 + t % 5, t * 8 + 4 + c) for c in range(4)] + row(33 + t, t * 3 & 15) +
                                 [272, 10, 32, word(1 + (t & 1), t)]),
        }
        runs = [('ranges', self.dxil, ['--srv-ssbo']), ('ranges', self.dxil, []), ('heapcbv', self.dxil, ['--srv-ssbo', '--sm66']),
                ('wide', self.dxil, ['--srv-ssbo', '--sm66']), ('direct', self.dxil, ['--srv-ssbo', '--sm66']),
                ('ranges_bc', self.dxbc, ['--d3d12-heap']), ('ranges_bc', self.dxbc, ['--d3d12-tier3']),
                ('ranges_bc', self.dxbc, ['--d3d12-heap', '--d3d12-srv-ssbo']), ('heapcbv_bc', self.dxbc, ['--d3d12-tier3'])]
        for name, binary, flags in runs:
            printed = self.run_fixture(binary, self.probe_shader(name), *flags, '--print-final')
            for thread in range(8):
                got = nir_values.stores(printed, table, view, [1], thread)
                self.assertEqual([got.get(thread * 64 + 4 * w) for w in range(16)], want[name.split('_')[0]](thread),
                                 (name, flags, thread))

    def test_a_shader_may_declare_more_ranges_than_the_near_table(self):
        # the probe's MANYBUFFERS: t100-t403 are 128 slots and 176 heap ranges, 64 of them near
        offset = lambda r: 16 * r if r < 64 else 9232 + 16 * (r - 64)
        view = lambda k: [k << 16 | j for j in range(64)]
        for name, binary, flags in (('many', self.dxil, ['--srv-ssbo']), ('many', self.dxil, []),
                                    ('many_bc', self.dxbc, ['--d3d12-heap']),
                                    ('many_bc', self.dxbc, ['--d3d12-heap', '--d3d12-srv-ssbo'])):
            printed = self.run_fixture(binary, self.probe_shader(name), *flags, '--print-final')
            self.assertEqual(len(re.findall(r'^BINDING kind 1 .* flags 2$', printed, re.M)), 176)
            got = nir_values.stores(printed, {(1, 3): (100, 128)}, view, [1], 0, offset)
            self.assertEqual(got, {4 * k: (128 + k) << 16 | 1 for k in range(304)}, (name, flags))

    def test_a_shader_may_have_more_than_64_indexed_arrays(self):
        # the probe's MANYARRAYS: x0-x79, written and read at run-time indices
        for name, binary, flags in (('arrays', self.dxil, ['--srv-ssbo']), ('arrays_bc', self.dxbc, ['--d3d12-heap'])):
            printed = self.run_fixture(binary, self.probe_shader(name), *flags, '--print-final')
            self.assertIn('@load_scratch', printed)  # 80 arrays of 16 bytes are too much for the registers
            for thread in range(8):
                got = nir_values.stores(printed, {}, None, [1], thread)
                element = thread + 1 & 3
                self.assertEqual(got, {4 * (80 * thread + n): ((100 + n) << 16 | 100 * element + thread) +
                                       (0x1000 if thread + n & 3 == element else 0) for n in range(80)}, (name, thread))

    def test_a_range_is_its_declaration_whatever_the_immediate(self):
        # T[r0.x + 1003] of a range that begins at t1003: FXC keeps the range's first register as the immediate, the
        # token format takes any split. The slot of the immediate alone may be a neighbour of another stride or kind.
        code = (DXBC / 'cs51rangebase.dxbc').read_bytes()
        bases = (1003, 2009, 3014, 4004, 5000)
        words = lambda k: [k << 16 | j for j in range(64 + 4 * (k & 7))]

        def view(k):
            if 2014 <= k <= 2016:
                return nir_values.Texture((k, k + 100), k & 7)
            return nir_values.Rows(words(k)[:64]) if 5000 <= k < 9000 else words(k)

        table = {(1, 0): (1000, 0), (0, 0): (4000, 5000), (1, 1): (5000, 9000)}

        def run(shift, root, flags, thread, view=view):
            tokens = list(struct.unpack(f'<{len(code) // 4}I', code))
            for first in bases:
                uses = [i for i, v in enumerate(tokens) if v == first][2:]  # not RDEF's and the declaration
                self.assertTrue(uses, first)
                for i in uses:
                    tokens[i] = first + shift & 0xffffffff
            path = Path(self.tmp.name) / 'base.dxbc'
            path.write_bytes(struct.pack(f'<{len(tokens)}I', *tokens))
            printed = self.run_fixture(self.dxbc, path, *flags, '--print-final')
            self.assertIn('TRANSLATED', printed, (shift, flags))
            got = nir_values.stores(printed, table, view, [root & 0xffffffff], thread)
            return [got[80 * thread + 4 * w] for w in range(20)]

        for flags in (['--d3d12-heap'], ['--d3d12-heap', '--d3d12-srv-ssbo'], ['--d3d12-tier3']):
            for thread in range(3):
                item, raw, tex, rows, heap = 3 + thread, 1009 + thread, 2014 + thread, 5004 + thread, 9000 + thread
                want = (words(item)[8 * thread + 4:][:4] + words(raw)[4 * thread:][:4] + words(rows)[4 * thread:][:4] +
                        [len(words(item)) // 8, tex, tex & 7, words(0)[4 * thread] + words(5000)[4 * thread + 1]] +
                        words(heap)[4 * thread:][:4])
                for shift in (0, -1, -2, 1, 7, -1003):
                    self.assertEqual(run(shift, -shift, flags, thread), want, (flags, thread, shift))
            # below the range and past it: its last register, not what lies in the slots around it
            for root in (-1, 5):
                self.assertEqual(run(0, root, flags, 0)[:12], words(7)[4:8] + words(1012)[:4] + words(5006)[:4], (flags, root))
                self.assertEqual(run(0, root, flags, 0)[12:15], [len(words(7)) // 8, 2016, 2016 & 7], (flags, root))

    def test_far_sampler_ranges(self):
        # 16 samplers in slots, 84 heap ranges before the 32 of the textures
        out = self.run_fixture(self.dxil, DXIL / 'many_samplers_cs.dxil', '--srv-ssbo', '--print-final')
        kinds = re.findall(r'^BINDING kind (\d) id \d+ space 0 reg \d+ slot (\d+) flags 2$', out, re.M)
        self.assertEqual([k for k, _ in kinds], ['3'] * 84 + ['1'] * 32)
        self.assertEqual([int(s) for _, s in kinds], list(range(116)))
        constants = dict(re.findall(r'(%\d+) = load_const \((0x[0-9a-f]+)', out))
        rows = {int(constants[at], 16) for slot, at in re.findall(r'@load_ubo \((%\d+) [^,]*, (%\d+) \(0x', out)
                if int(constants[slot], 16) == 14}
        self.assertEqual(rows, {16 * r for r in range(64)} | {9232 + 16 * r for r in range(52)})

    def test_queries_and_an_index_past_the_range(self):
        def view(k):
            return nir_values.Texture((100 + k, 200 + k), 1 + k) if k < 32 else nir_values.Rows(k << 16 | j for j in range(64))

        table = {(1, 0): (0, 0), (1, 1): (0, 4), (0, 0): (1, 32)}
        for path, binary, flags in ((DXIL / 'range_queries_cs.dxil', self.dxil, ['--srv-ssbo']),
                                    (DXBC / 'cs51rangequeries.dxbc', self.dxbc, ['--d3d12-heap'])):
            printed = self.run_fixture(binary, path, *flags, '--print-final')
            for thread in range(8):
                got = nir_values.stores(printed, table, view, [1], thread)
                a, b, c = thread & 3, 5 + thread, 32 + min(1 + thread, 2)
                self.assertEqual([got[thread * 48 + 4 * w] for w in range(12)],
                                 [100 + a, 200 + a, 1 + a, 0, 100 + b, 200 + b, 1 + b, 0] + [c << 16 | 4 + j for j in range(4)],
                                 (path.name, thread))
            # an index of -1 must not leave the range upwards either
            nir_values.stores(printed, table, view, [0xffffffff], 0)

    def test_long_binding_maps_share_only_equal_tails(self):
        # maps are copied by value and kept for the life of a pipeline: their
        # bindings past the map's own must stay what they were filled with
        code = """#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "dxbc_parse.h"
static void check(const struct dxbc_binding_map *map, uint32_t count, uint32_t salt) {
   assert(map->active == 1 && map->count == count && !!map->more == (count > DXBC_BINDING_MAP_MAX));
   for (uint32_t i = 0; i < count; ++i)
      assert(dxbc_binding_at(map, i)->reg == i + (i == 236 ? salt : 0));
}
int main(void) {
   static const uint32_t counts[] = {0, 5, 230, 234, 240, 233, 240, 240}, salts[] = {0, 0, 0, 0, 0, 0, 9, 0};
   struct dxbc_binding_map maps[8];
   for (int m = 0; m < 8; ++m) {
      struct dxbc_binding *b = calloc(counts[m] + 1, sizeof(*b));
      for (uint32_t i = 0; i < counts[m]; ++i)
         b[i].reg = i + (i == 236 ? salts[m] : 0);
      assert(dxbc_binding_map_fill(&maps[m], b, counts[m]));
      free(b);
   }
   for (int m = 0; m < 8; ++m)
      check(&maps[m], counts[m], salts[m]);
   assert(maps[4].more == maps[7].more && maps[4].more != maps[6].more);
   return 0;
}
"""
        dxbc = base.ROOT / 'drivers/apple-agx/mesa/dxbc'
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'maps'
            (Path(tmp) / 'maps.c').write_text(code)
            subprocess.run(['clang', '-std=gnu11', '-g', '-fsanitize=address,undefined', '-I', str(dxbc), str(Path(tmp) / 'maps.c'),
                            str(dxbc / 'dxbc_parse.c'), '-o', str(exe)], check=True, capture_output=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


    def test_threads_that_add_one_tail_get_one_pointer(self):
        # maps are compared with memcmp, their tails so by the pointer: two equal tails refuse a pipeline variant.
        # The allocation of a new tail is where the other thread wins the race here, each time; then eight real ones.
        code = '''#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
static void *hooked_malloc(size_t);
#define malloc hooked_malloc
#include "dxbc_parse.c"
#undef malloc
enum { COUNT = DXBC_BINDING_MAP_MAX + 8, THREADS = 8, ROUNDS = 2000 };
static struct dxbc_binding rival[COUNT];
static struct dxbc_binding_map won;
static int race; /* 1: the rival adds the same tail, 2: another one */
static void *hooked_malloc(size_t bytes) {
   if (race) { race = 0; assert(dxbc_binding_map_fill(&won, rival, COUNT)); }
   return malloc(bytes);
}
static struct dxbc_binding_map maps[THREADS][ROUNDS];
static uint32_t ready;
static void *work(void *arg) {
   const size_t t = (size_t)arg;
   struct dxbc_binding b[COUNT] = {0};
   for (uint32_t r = 0; r < ROUNDS; ++r) {
      __atomic_add_fetch(&ready, 1, __ATOMIC_ACQ_REL);
      while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) < (r + 1) * THREADS) ;
      b[COUNT - 1].reg = 1000 + r;
      assert(dxbc_binding_map_fill(&maps[t][r], b, COUNT));
   }
   return NULL;
}
int main(void) {
   struct dxbc_binding b[COUNT] = {0};
   struct dxbc_binding_map map;
   b[COUNT - 1].reg = rival[COUNT - 1].reg = 1; race = 1;
   assert(dxbc_binding_map_fill(&map, b, COUNT) && map.more == won.more && !memcmp(&map, &won, sizeof(map)));
   b[COUNT - 1].reg = 2; rival[COUNT - 1].reg = 3; race = 2;
   assert(dxbc_binding_map_fill(&map, b, COUNT) && map.more != won.more && map.more[7].reg == 2 && won.more[7].reg == 3);
   struct dxbc_binding_map again;
   assert(dxbc_binding_map_fill(&again, rival, COUNT) && again.more == won.more);
   pthread_t threads[THREADS];
   for (size_t t = 0; t < THREADS; ++t) assert(!pthread_create(&threads[t], NULL, work, (void *)t));
   for (size_t t = 0; t < THREADS; ++t) pthread_join(threads[t], NULL);
   for (int r = 0; r < ROUNDS; ++r) {
      assert(maps[0][r].more[7].reg == 1000 + r);
      for (int t = 1; t < THREADS; ++t) assert(maps[t][r].more == maps[0][r].more);
   }
   return 0;
}
'''
        dxbc = base.ROOT / 'drivers/apple-agx/mesa/dxbc'
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / 'race.c').write_text(code)
            for sanitizer in ('address,undefined', 'thread'):
                exe = Path(tmp) / sanitizer[:6]
                subprocess.run(['clang', '-std=gnu11', '-g', '-O1', f'-fsanitize={sanitizer}', '-I', str(dxbc),
                                str(Path(tmp) / 'race.c'), '-o', str(exe)], check=True, capture_output=True)
                r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
                self.assertEqual(r.returncode, 0, r.stderr[-2000:])


class BindingTierSwitch(unittest.TestCase):
    def test_tier_3_and_shader_model_6_6_by_interface(self):
        source = (base.ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()

        def function(name):
            start = source.index(f'static bool {name}() {{')
            return source[start:source.index('\n}\n', start) + 3]

        code = """#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define APPLE_AGX_D3D12_NATIVE_OWNER
static unsigned GetEnvironmentVariableA(const char *n, char *v, unsigned size) {
    const char *e = getenv(n);
    if (!e) return 0;
    if (strlen(e) >= size) return (unsigned)strlen(e) + 1;
    strcpy(v, e);
    return (unsigned)strlen(e);
}
static int interface_number;
static bool Negotiated0076() { return interface_number == 76; }
static bool Negotiated0094() { return interface_number == 94; }
static bool ShaderModel6Enabled() { return !getenv("NO_SM6"); }
""" + function('DirectHeaps') + function('ShaderModel66') + """
int main(int, char **argv) {
    interface_number = atoi(argv[1]);
    printf("%d%d", DirectHeaps(), ShaderModel66());
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'tier'
            (Path(tmp) / 'tier.cpp').write_text(code)
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror', str(Path(tmp) / 'tier.cpp'),
                            '-o', str(exe)], check=True, capture_output=True)

            def run(interface, tier3=None, sm66=None, **more):
                env = {k: v for k, v in (('APPLE_AGX_D3D12_BINDING_TIER3', tier3), ('APPLE_AGX_D3D12_SM66', sm66)) if v}
                return subprocess.run([str(exe), str(interface)], env={**env, **more}, capture_output=True, text=True,
                                      check=True).stdout

            for sm66 in (None, '1'):
                want66 = '1' if sm66 else '0'
                self.assertEqual(run(76, None, sm66), '00')
                self.assertEqual(run(76, '0', sm66), '00')
                self.assertEqual(run(76, '1', sm66), '10')
                self.assertEqual(run(94, None, sm66), '1' + want66)
                self.assertEqual(run(94, '1', sm66), '1' + want66)
                self.assertEqual(run(94, '0', sm66), '00')
                self.assertEqual(run(42, '1', sm66), '00')
                self.assertEqual(run(76, '1', sm66, NO_SM6='1'), '00')


if __name__ == '__main__':
    unittest.main()
