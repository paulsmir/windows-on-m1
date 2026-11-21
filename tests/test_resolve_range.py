"""GPU-COLD-3 §9 (T): ResolveQueryData of a timestamp heap with one launch per run (APPLE_AGX_D3D12_RESOLVE_RANGE=1).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- Which recorded resolve produces which launches (the deterministic part): consecutive present queries -> one range
  launch (2..64) or the single path (1), consecutive missing queries -> one clear; every query still lands at
  offset + 8 i; a plan that does not fit falls back to the per-query path, never a truncated resolve.
- The projected range resolve does what n single resolves do (flush the writers, reference every source BO, upload the
  same sources and seeds, write the whole destination range) and refuses anything it cannot resolve the same way.
- Off by default: with the switch absent the owner keeps one launch per query.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT, project

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
OWNER = WINSYS / 'agx_d3d12_windows.cpp'

PLAN = r'''
#include <assert.h>
#include <stdio.h>
#include "agx_win32_resolve_range.h"
static int q;
static void plan(const char *pattern, unsigned max, unsigned cap) {
   const void *queries[128];
   AGX_WIN32_RESOLVE_RUN runs[128];
   unsigned n = 0, i;
   for (; pattern[n]; ++n) queries[n] = pattern[n] == 'q' ? (const void *)&q : 0;
   const unsigned count = AgxWin32ResolvePlan(queries, n, max, runs, cap);
   printf("%s:", n <= 12 ? pattern : "long");
   for (i = 0; i < count; ++i) printf(" %c%u@%u", "RSZ"[runs[i].Kind], runs[i].Count, runs[i].First);
   printf(" |launches %u today %u\n", count, n);
}
int main(void) {
   char many[71];
   plan("qqq", 64, 8);
   plan("q", 64, 8);
   plan("q00qq", 64, 8);
   plan("0000", 64, 8);
   plan("qq0q0qq", 64, 8);
   for (unsigned i = 0; i < 70; ++i) many[i] = 'q';
   many[70] = 0;
   plan(many, 64, 8);          /* 64 + 6 */
   many[65] = 0;
   plan(many, 64, 8);          /* 64 + 1 */
   plan("q0q0q", 64, 2);       /* does not fit the run list: 0 (per-query path) */
   assert(AgxWin32ResolvePlan(0, 3, 64, 0, 8) == 0);
   return 0;
}
'''


def run_plan():
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / 'p.c', Path(tmp) / 'p'
        c.write_text(PLAN)
        subprocess.run(['clang', '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-I', str(WINSYS), str(c), '-o', str(exe)], check=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.splitlines()


class ResolveRange(unittest.TestCase):
    def test_plan_runs_and_launch_counts(self):
        self.assertEqual(run_plan(), [
            'qqq: R3@0 |launches 1 today 3',
            'q: S1@0 |launches 1 today 1',
            'q00qq: S1@0 Z2@1 R2@3 |launches 3 today 5',
            '0000: Z4@0 |launches 1 today 4',
            'qq0q0qq: R2@0 Z1@2 S1@3 Z1@4 R2@5 |launches 5 today 7',
            'long: R64@0 R6@64 |launches 2 today 70',
            'long: R64@0 S1@64 |launches 2 today 65',
            'q0q0q: |launches 0 today 5',
        ])

    def test_projected_range_resolve(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = project(Path(tmp) / 'native')
            query = (out / 'src/gallium/drivers/asahi/agx_query.c').read_text()
            shaders = (out / 'src/asahi/lib/libagx_shaders.h').read_text()
        fn = query[query.index('AgxWin32AsahiQueryResolveTimestampRange(struct pipe_context *pipe'):]
        fn = fn[:fn.index('\n}\n')]
        for line in ('if (n < 2 || n > AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX || !prsrc)',
                     'if (!q || q->type != PIPE_QUERY_TIMESTAMP || q->windows_timestamp_count > AGX_MAX_BATCHES)',
                     'flush_query_writers(ctx, (struct agx_query *)queries[i], "timestamp range");',
                     'agx_batch_add_bo(batch, bo);',
                     'desc[i].destination_gpu = agx_map_gpu(rsrc) + offset + 8ull * i;',
                     'agx_batch_writes_range(batch, rsrc, offset, 8u * n);',
                     'libagx_win32_query_timestamp_range(batch, agx_1d(n), AGX_BARRIER_ALL, descriptors, n);'):
            self.assertIn(line, fn)
        self.assertEqual(fn.count('libagx_win32_query_timestamp_range('), 1, 'one launch per range')
        cp = query[query.index('AgxWin32AsahiQueryResolveCopyRange(struct pipe_context *pipe'):]
        cp = cp[:cp.index('\n}\n')]
        for line in ('if (!q || q->type != PIPE_QUERY_PIPELINE_STATISTICS_SINGLE)',
                     'flush_query_writers(ctx, (struct agx_query *)queries[i], "statistics range");',
                     'agx_add_query_to_batch(batch, q);',
                     'sources[i] = q->ptr.gpu;',
                     'desc[i].seed = 0;', 'desc[i].count = 1;',
                     'desc[i].destination_gpu = agx_map_gpu(rsrc) + offset + 8ull * i;',
                     'agx_batch_writes_range(batch, rsrc, offset, 8u * n);'):
            self.assertIn(line, cp)
        self.assertEqual(cp.count('libagx_win32_query_timestamp_range('), 1, 'one launch per statistics range')
        enum = shaders[shaders.index('enum libagx_program {'):]
        enum = enum[:enum.index('};')]
        self.assertIn('    LIBAGX_WIN32_QUERY_TIMESTAMP,\n    LIBAGX_WIN32_QUERY_TIMESTAMP_RANGE,\n', enum)
        self.assertLess(enum.index('LIBAGX_WIN32_QUERY_TIMESTAMP_RANGE,'), enum.index('LIBAGX_NUM_PROGRAMS'))
        self.assertIn('struct libagx_win32_query_timestamp_range_args {', shaders)
        self.assertIn('int AgxWin32AsahiQueryResolveTimestampRange(struct pipe_context *, struct pipe_query **Queries,',
                      (WINSYS / 'agx_win32_asahi_scene.h').read_text())

    def test_owner_wiring(self):
        owner = OWNER.read_text()
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_RESOLVE_RANGE", value, sizeof(value)) == 1 && value[0] == \'1\'',
                      owner)
        fn = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerResolveQueries('):]
        fn = fn[:fn.index('\n}\n')]
        self.assertIn('const bool range_timestamps = heap->Type == 1 && values == 1u;', fn)
        self.assertIn('const bool range_statistics = heap->Type == 2 && heap->Slots == values;', fn)
        self.assertIn('if (owner_resolve_range_enabled() && (range_timestamps || range_statistics) && slots >= 2u &&', fn)
        # slot j of the flattened range is the native loop's (query i, value v) at offset + 8 j
        self.assertIn(': heap->Query[start * heap->Slots + j];', fn)
        self.assertIn('queries[j] = range_timestamps ? heap->Query[(start + j) * heap->Slots]', fn)
        # a range the projection did not take falls back to the per-query path for that run
        self.assertIn('? AgxWin32AsahiQueryResolveTimestampRange(pipe, &queries[run.First], run.Count, resource, at)', fn)
        self.assertIn(': AgxWin32AsahiQueryResolveCopyRange(pipe, &queries[run.First], run.Count, resource, at))) {', fn)
        self.assertIn('pipe->clear_buffer(pipe, resource, at, 8u * run.Count, &zero, 8);', fn)
        # no plan (0 runs): the old loop below still runs
        self.assertLess(fn.index('if (planned) {'), fn.index('  for (unsigned i = 0; i < count; ++i) {\n    for (unsigned v = 0; v < values; ++v) {'))

    def test_owner_replay_range_equals_per_query(self):
        """Recorded resolve sequence through the real owner region, switch off vs on: identical destination bytes
        (neighbours included); launches per resolve drop from one per slot to one per run."""
        from test_d3d12_query_owner import PRELUDE
        prelude = PRELUDE.replace('struct pipe_resource {uint64_t data[64];};', 'struct pipe_resource {uint64_t data[256];};')
        prelude = prelude.replace('q->result=0x100000000ull+q->index+1;', 'q->result=0x100000000ull*(++sequence)+q->index+1;')
        old_clear = 'assert(bytes==8&&size==8&&*(const uint64_t *)zero==0);gpu.push_back({nullptr,dst,at});'
        self.assertEqual(prelude.count(old_clear), 1)
        prelude = prelude.replace(old_clear, 'assert(bytes%8==0&&bytes&&size==8&&*(const uint64_t *)zero==0);++launches;'
                                  'for(unsigned b=0;b<bytes;b+=8)gpu.push_back({nullptr,dst,at+b});')
        old_get = 'gpu.push_back({q,dst,at});if(fault_on_emit)'
        self.assertEqual(prelude.count(old_get), 1)
        prelude = prelude.replace(old_get, '++launches;gpu.push_back({q,dst,at});if(fault_on_emit)')
        prelude = prelude.replace('#include <cassert>', 'static unsigned long long sequence; static unsigned launches; static bool range_on;\n#include <cassert>', 1)
        stubs = r"""
static unsigned long GetEnvironmentVariableA(const char *name, char *value, unsigned long size) {
 assert(!strcmp(name, "APPLE_AGX_D3D12_RESOLVE_RANGE") && size >= 2);
 if (!range_on) return 0; value[0] = '1'; value[1] = 0; return 1; }
#define AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX 64u
static int range_launch(pipe_query **q, unsigned n, pipe_resource *dst, unsigned at) {
 assert(n >= 2 && n <= 64); ++launches;
 for (unsigned i = 0; i < n; ++i) { assert(q[i]); gpu.push_back({q[i], dst, at + 8u * i}); }
 return 1; }
static int AgxWin32AsahiQueryResolveTimestampRange(pipe_context *, pipe_query **q, unsigned n, pipe_resource *dst, unsigned at) {
 for (unsigned i = 0; i < n; ++i) assert(q[i]->type == PIPE_QUERY_TIMESTAMP);
 return range_launch(q, n, dst, at); }
static int AgxWin32AsahiQueryResolveCopyRange(pipe_context *, pipe_query **q, unsigned n, pipe_resource *dst, unsigned at) {
 for (unsigned i = 0; i < n; ++i) assert(q[i]->type == PIPE_QUERY_PIPELINE_STATISTICS_SINGLE);
 return range_launch(q, n, dst, at); }
int AgxWin32AsahiQueryGroupBegin(pipe_context *, unsigned, pipe_query **, unsigned) { return 0; }
"""
        program = r"""
static void dump(const char *tag, pipe_resource &r, unsigned before) {
 run_gpu(); printf("%s launches=%u", tag, launches - before);
 for (unsigned i = 0; i < 256; ++i) printf(" %llx", (unsigned long long)r.data[i]); printf("\n"); }
int main(int argc, char **argv) {
 assert(argc == 2); range_on = argv[1][0] == '1';
 pipe_context pipe; AGX_D3D12_OWNER owner{&pipe, 0};
 static pipe_resource r; AGX_D3D12_BUFFER dst{&r, sizeof(r)};
 AGX_D3D12_QUERY_HEAP *stats = nullptr, *times = nullptr;
 assert(AgxD3d12OwnerCreateQueryHeap(&owner, 2, 12, &stats) == S_OK);
 static const unsigned ended[] = {0, 1, 2, 3, 4, 5, 7, 9, 10, 11};
 for (unsigned i : ended) { assert(AgxD3d12OwnerQuery(&owner, stats, 3, i, 1) == S_OK); assert(AgxD3d12OwnerQuery(&owner, stats, 3, i, 0) == S_OK); }
 assert(AgxD3d12OwnerCreateQueryHeap(&owner, 1, 6, &times) == S_OK);
 static const unsigned stamped[] = {0, 1, 3, 4, 5};
 for (unsigned i : stamped) assert(AgxD3d12OwnerQuery(&owner, times, 2, i, 0) == S_OK);
 struct { AGX_D3D12_QUERY_HEAP *h; unsigned type, start, count, offset; } resolves[] = {
  {stats, 3, 0, 8, 8},    /* 66 present (split 64 + 2), 11 missing, 11 present */
  {stats, 3, 6, 6, 0},    /* missing, present, missing, 3 present */
  {stats, 3, 0, 12, 16},  /* 132 slots: over the range cap -> the per-query path in both modes */
  {stats, 3, 9, 1, 24},   /* one statistics query: GravityMark's per-pass resolve */
  {times, 2, 0, 6, 32},   /* 2 stamps, missing, 3 stamps */
  {times, 2, 4, 1, 0},    /* one timestamp: below the range minimum */
 };
 for (auto &q : resolves) {
  memset(&r, 0xcc, sizeof(r)); const unsigned before = launches;
  assert(AgxD3d12OwnerResolveQueries(&owner, q.h, q.type, q.start, q.count, &dst, q.offset) == S_OK);
  dump("resolve", r, before);
 }
 AgxD3d12OwnerDestroyQueryHeap(&owner, stats); AgxD3d12OwnerDestroyQueryHeap(&owner, times); return 0; }
"""
        text = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        begin = text.index('struct AGX_D3D12_QUERY_HEAP {')
        end = text.index('/* C7c:', begin)
        with tempfile.TemporaryDirectory(prefix='resolve-range-') as td:
            p = Path(td)
            (p / 'owner.cpp').write_text('#define APPLE_AGX_GPUVA_WINSYS 1\n' + prelude + '#include <cstdio>\n' + stubs +
                                         '#include "' + str(WINSYS / 'agx_win32_resolve_range.h') + '"\n' +
                                         text[begin:end] + program)
            build = subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined', str(p / 'owner.cpp'),
                                    '-o', str(p / 'owner')], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            runs = {}
            for mode in ('0', '1'):
                run = subprocess.run([str(p / 'owner'), mode], capture_output=True, text=True, timeout=30)
                self.assertEqual(run.returncode, 0, run.stderr)
                runs[mode] = [line.split(' ', 2) for line in run.stdout.splitlines()]
        self.assertEqual(len(runs['0']), 6)
        for off, on in zip(runs['0'], runs['1']):
            self.assertEqual(off[2], on[2], 'range resolve must write exactly the per-query bytes')
        self.assertEqual([int(r[1].split('=')[1]) for r in runs['0']], [88, 66, 132, 11, 6, 1])
        self.assertEqual([int(r[1].split('=')[1]) for r in runs['1']], [4, 4, 132, 1, 3, 1])
        # the recorded values are really there (not two equal blank buffers)
        words = runs['1'][3][2].split()
        self.assertEqual(words[2], 'cccccccccccccccc')
        self.assertTrue(all(w != 'cccccccccccccccc' and w != '0' for w in words[3:14]))
        self.assertEqual(words[14], 'cccccccccccccccc')

    def test_probe_rrq_step(self):
        """The hardware identity check: RRQ is a named isolated step, prints the arm's switch, the deterministic
        statistics fingerprint the kit compares across arms, and covers gaps, a gap-first sub-range, one query and a
        timestamp range."""
        probe = (ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe.c').read_text()
        self.assertIn('{"RRQ", rrq_resolve_range},', probe)
        fn = probe[probe.index('static int rrq_resolve_range('):]
        fn = fn[:fn.index('\n}\n')]
        for line in ('GetEnvironmentVariableA("APPLE_AGX_D3D12_RESOLVE_RANGE"',
                     'ResolveQueryData(list, stats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 0, 8, results, 0);',
                     'ResolveQueryData(list, stats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 3, 4, results, 1024);',
                     'ResolveQueryData(list, stats, D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 4, 1, results, 2048);',
                     'ResolveQueryData(list, times, D3D12_QUERY_TYPE_TIMESTAMP, 0, 6, results, 3072);',
                     'printf("RRQ_STATS fnv=%016llx bad=%u cs_bad=%u', 'printf("AGX_D3D12_RRQ: %s mode=%s\\n"',
                     'memset(bytes, 0xa5, 65536);'):
            self.assertIn(line, fn)


if __name__ == '__main__':
    unittest.main()
