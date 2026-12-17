"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Timestamp GPU resolves must reduce the immutable End seed and every retained
producer's full unsigned 64-bit value, including 128 outstanding batches.
Execute the actual OpenCL body under sanitizers, reproduce the G13 binaries,
and compile/link the projected dispatch ABI and both native program tables.
"""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT, local_tree, project
from test_dxbc_to_nir import host_flags

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
SCRIPTS = ROOT / 'drivers/apple-agx/mesa/scripts'
KERNEL = WINSYS / 'agx_win32_query_timestamp.cl'
BUNDLE = WINSYS / 'query-timestamp-generated'


def module(name):
    script = SCRIPTS / ('native-asahi-' + name + '.py')
    spec = importlib.util.spec_from_file_location(name.replace('-', '_'), script)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


PROGRAM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#define global
#include "compiler/libcl/libcl.h"
#undef KERNEL
#define KERNEL(n) void
static unsigned host_global_id; /* the range kernel's invocation index on the host */
static unsigned get_global_id(unsigned dim) { (void)dim; return host_global_id; }
#include "agx_win32_query_timestamp.cl"

/* GPU-COLD-3 §9 (T): the range kernel, run as every invocation of agx_1d(32 x groups), writes exactly what the
 * single-query kernel writes for each descriptor, and nothing past count. */
static void range_matches_single(unsigned n, unsigned seed_base)
{
   static uint64_t values[64][8], addresses[64][8], single[64], range[66];
   struct agx_win32_query_timestamp_range_desc desc[64];
   for (unsigned q = 0; q < n; ++q) {
      const unsigned sources = (q * 7u + seed_base) % 9u; /* 0..8 sources, some queries with none */
      for (unsigned s = 0; s < sources; ++s) {
         values[q][s] = (0x9e3779b97f4a7c15ull * (q + 1u) * (s + 3u)) ^ seed_base;
         addresses[q][s] = (uintptr_t)&values[q][s];
      }
      desc[q].addresses_gpu = (uintptr_t)addresses[q];
      desc[q].seed = 0x1000ull * q + seed_base;
      desc[q].destination_gpu = (uintptr_t)&range[q + 1u];
      desc[q].count = sources;
      desc[q].pad = 0;
      libagx_win32_query_timestamp((uintptr_t)addresses[q], sources, desc[q].seed, (uintptr_t)&single[q]);
   }
   range[0] = range[n + 1u] = 0x5a5a5a5a5a5a5a5aull;
   for (host_global_id = 0; host_global_id < 64u + 32u; ++host_global_id)
      libagx_win32_query_timestamp_range((uintptr_t)desc, n);
   for (unsigned q = 0; q < n; ++q)
      assert(range[q + 1u] == single[q]);
   assert(range[0] == 0x5a5a5a5a5a5a5a5aull && range[n + 1u] == 0x5a5a5a5a5a5a5a5aull);
}

static void run(const uint64_t *values, unsigned count, uint64_t seed,
                uint64_t expected)
{
   uint64_t *addresses = count ? malloc(count * sizeof(uint64_t)) : NULL;
   for (unsigned i = 0; i < count; ++i)
      addresses[i] = (uintptr_t)&values[i];
   uint64_t destination[] = {0xaabbccddeeff0011ull, 17, 0x2233445566778899ull};
   libagx_win32_query_timestamp((uintptr_t)addresses, count, seed,
                               (uintptr_t)&destination[1]);
   assert(destination[0] == 0xaabbccddeeff0011ull);
   assert(destination[1] == expected);
   assert(destination[2] == 0x2233445566778899ull);
   free(addresses);
}

int main(void)
{
   run(NULL, 0, 0, 0);
   run(NULL, 0, 0xffffffffff123456ull, 0xffffffffff123456ull);
   uint64_t small[] = {0, 5, 2};
   run(small, 3, 4, 5);
   run(small, 3, 9, 9);
   uint64_t high[] = {0xffffffffull, 0x100000000ull, 0x8000000000000000ull,
                     0x7fffffffffffffffull, UINT64_MAX, 4};
   run(high, 4, 0, 0x8000000000000000ull);
   run(high, 6, 0x8000000000000001ull, UINT64_MAX);
   run(high, 4, UINT64_MAX, UINT64_MAX);
   uint64_t many[128] = {0};
   for (unsigned n = 1; n <= 128; ++n) {
      many[n - 1] = 0x12345678abcdef00ull;
      run(many, n, 0x12345678abcdeeffull, 0x12345678abcdef00ull);
      many[n - 1] = 0;
   }
   /* A late producer update is visible through its address, never a copied
    * source value; a reused destination cannot seed the next reduction. */
   uint64_t source = 4, address = (uintptr_t)&source, destination = UINT64_MAX;
   source = 0x100000001ull;
   libagx_win32_query_timestamp((uintptr_t)&address, 1, 7, (uintptr_t)&destination);
   assert(destination == 0x100000001ull);
   /* Out-of-contract counts must not dereference an invalid source pointer. */
   destination = 0x1122334455667788ull;
   libagx_win32_query_timestamp(0, 129, 0, (uintptr_t)&destination);
   libagx_win32_query_timestamp(0, UINT32_MAX, 0, (uintptr_t)&destination);
   assert(destination == 0x1122334455667788ull);
   for (unsigned n = 1; n <= AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX; ++n)
      range_matches_single(n, n * 13u);
   /* over the range cap or a descriptor over the source cap: nothing written */
   {
      uint64_t out = 7;
      struct agx_win32_query_timestamp_range_desc d = {0, 0, (uintptr_t)&out, AGX_WIN32_QUERY_TIMESTAMP_MAX_SOURCES + 1u, 0};
      host_global_id = 0;
      libagx_win32_query_timestamp_range((uintptr_t)&d, 1);
      assert(out == 7);
      d.count = 0;
      libagx_win32_query_timestamp_range((uintptr_t)&d, AGX_WIN32_QUERY_TIMESTAMP_RANGE_MAX + 1u);
      assert(out == 7);
      libagx_win32_query_timestamp_range((uintptr_t)&d, 1);
      assert(out == 0); /* count 0, seed 0 */
   }
   /* the statistics copy: one source, seed 0 -> exactly the source value (libagx_copy_query_gl's U64 copy) */
   {
      static const uint64_t values[] = {0, 1, 0x8000000000000000ull, UINT64_MAX, 0x0123456789abcdefull};
      for (unsigned i = 0; i < 5; ++i) {
         uint64_t address = (uintptr_t)&values[i], out = 0x77;
         struct agx_win32_query_timestamp_range_desc d = {(uintptr_t)&address, 0, (uintptr_t)&out, 1, 0};
         host_global_id = 0;
         libagx_win32_query_timestamp_range((uintptr_t)&d, 1);
         assert(out == values[i]);
      }
   }
   return 0;
}
'''


class QueryTimestampKernel(unittest.TestCase):
    drop_level_tile_library = False  # RED proof only: header lists the level tiling programs, tables do not

    def test_planted_missing_level_tile_tables_fail(self):
        self.drop_level_tile_library = True
        try:
            with self.assertRaises(AssertionError) as caught:
                self.test_projected_dispatch_links_both_tables_and_preserves_existing_programs()
        finally:
            self.drop_level_tile_library = False
        self.assertIn('libagx_g13g[i] && libagx_g13x[i]', str(caught.exception))

    def test_actual_kernel_unsigned_reduction_bounds_and_destination(self):
        self.assertTrue(KERNEL.is_file(), 'GPU timestamp reduction kernel is missing')
        mesa = local_tree('reference', 'mesa')
        self.assertIsNotNone(mesa)
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            (p / 'test.c').write_text(PROGRAM)
            result = subprocess.run([
                'clang', '-std=c11', '-Wall', '-Werror',
                '-fsanitize=address,undefined', '-I' + str(WINSYS),
                '-I' + str(mesa / 'src'), str(p / 'test.c'), '-o', str(p / 'test'),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_real_g13_compilation_reproduces_pinned_bundle(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        Editing the kernel without regenerating both chips, changing the host
        compiler, or tampering with a shipped binary must fail verification.
        """
        generator = SCRIPTS / 'generate-query-timestamp.py'
        self.assertTrue(generator.is_file(), 'Timestamp shader generator is missing')
        mesa = local_tree('reference', 'mesa')
        build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        self.assertIsNotNone(mesa)
        self.assertIsNotNone(build)
        projection = module('query-timestamp')
        self.assertEqual(projection.generated(ROOT), BUNDLE)
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            result = subprocess.run([
                sys.executable, str(generator), '--mesa-source', str(mesa),
                '--mesa-build', str(build), '--output', str(p / 'generated'),
            ], capture_output=True, text=True, timeout=120)
            self.assertEqual(result.returncode, 0, result.stderr)
            manifest = json.loads((BUNDLE / 'manifest.json').read_text())
            self.assertEqual(manifest['targets'], ['g13g', 'g13x'])
            self.assertEqual(json.loads((p / 'generated/manifest.json').read_text()), manifest)
            for name, digest in manifest['outputs'].items():
                with self.subTest(output=name):
                    self.assertEqual(hashlib.sha256((p / 'generated' / name).read_bytes()).hexdigest(), digest)
            for corrupt in ('agx_win32_query_timestamp.cl', 'agx_win32_query_timestamp_shaders.c'):
                copy_root = p / corrupt
                copy_winsys = copy_root / 'drivers/apple-agx/mesa/winsys'
                copy_winsys.mkdir(parents=True)
                (copy_winsys.parent / 'scripts').mkdir()
                shutil.copy2(generator, copy_winsys.parent / 'scripts' / generator.name)
                shutil.copytree(BUNDLE, copy_winsys / BUNDLE.name)
                for name in ('agx_win32_query_timestamp.cl', 'agx_win32_query_timestamp.h'):
                    shutil.copy2(WINSYS / name, copy_winsys / name)
                victim = copy_winsys / corrupt if corrupt.endswith('.cl') else copy_winsys / BUNDLE.name / corrupt
                victim.write_bytes(victim.read_bytes() + b'\n')
                with self.assertRaises(RuntimeError):
                    projection.generated(copy_root)

    def test_projected_dispatch_links_both_tables_and_preserves_existing_programs(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        Header-only insertion or mismatched enum/table indices would dispatch
        the wrong binary. Link the real projected library and invoke its macro.
        """
        self.assertTrue((SCRIPTS / 'native-asahi-query-timestamp.py').is_file(),
                        'Timestamp projection is missing')
        mesa = local_tree('reference', 'mesa')
        build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            out = project(p / 'native')
            source = (build / 'src/asahi/lib/libagx_shaders.c').read_text()
            source = module('indirect-stream').project_library_c(source, ROOT)
            source = module('query-timestamp').project_library_c(source, ROOT)
            # The projected header enumerates every Windows program (RC67).
            source = module('query-ia').project_library_c(source, ROOT)
            # LVL-GPU: the level tiling programs, after query-ia as in build-asahi-runtime-closure.py
            if not self.drop_level_tile_library:
                source = module('level-tile').project_library_c(source, ROOT)
            library = out / 'src/asahi/lib/libagx_shaders.c'
            library.write_text(source)
            (p / 'test.c').write_text(r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "libagx_shaders.h"
static unsigned calls;
static void dispatch(unsigned context, unsigned grid, unsigned barrier,
                     enum libagx_program program, const void *data, unsigned size)
{
   assert(context == 11 && grid == 1 && barrier == 23);
   assert(program == LIBAGX_WIN32_QUERY_TIMESTAMP);
   assert(size == sizeof(struct libagx_win32_query_timestamp_args));
   struct libagx_win32_query_timestamp_args args;
   memcpy(&args, data, sizeof(args));
   assert(args.addresses_array_gpu == 0x1122334455667788ull);
   assert(args.count == 128 && args.seed == 0xffeeddccbbaa9988ull);
   assert(args.destination_gpu == 0x8877665544332211ull);
   ++calls;
}
#define MESA_DISPATCH_PRECOMP dispatch
int main(void)
{
   libagx_win32_query_timestamp(11, 1, 23, 0x1122334455667788ull,
                               128, 0xffeeddccbbaa9988ull, 0x8877665544332211ull);
   assert(calls == 1);
   for (unsigned i = 0; i < LIBAGX_NUM_PROGRAMS; ++i) {
      assert(libagx_g13g[i] && libagx_g13x[i]);
   }
   assert(libagx_g13g[LIBAGX_WIN32_QUERY_TIMESTAMP] != libagx_g13g[LIBAGX_WIN32_INDIRECT_STREAM]);
   assert(libagx_g13x[LIBAGX_WIN32_QUERY_TIMESTAMP] != libagx_g13x[LIBAGX_HELPER]);
   /* LVL-GPU: five distinct level tiling binaries per chip, none of them the timestamp program (a chip pair may share
    * one array: the generator deduplicates identical G13G / G13X binaries, as the timestamp bundle does) */
   const enum libagx_program tile[] = {LIBAGX_WIN32_TILE_LEVEL_U8, LIBAGX_WIN32_TILE_LEVEL_U16, LIBAGX_WIN32_TILE_LEVEL_U32,
                                       LIBAGX_WIN32_TILE_LEVEL_U64, LIBAGX_WIN32_TILE_LEVEL_U128};
   for (unsigned i = 0; i < 5; ++i) {
      assert(libagx_g13g[tile[i]] && libagx_g13x[tile[i]]);
      assert(libagx_g13g[tile[i]] != libagx_g13g[LIBAGX_WIN32_QUERY_TIMESTAMP]);
      assert(libagx_g13x[tile[i]] != libagx_g13x[LIBAGX_WIN32_QUERY_TIMESTAMP]);
      for (unsigned j = 0; j < i; ++j)
         assert(libagx_g13g[tile[i]] != libagx_g13g[tile[j]] && libagx_g13x[tile[i]] != libagx_g13x[tile[j]]);
   }
   return 0;
}
''')
            result = subprocess.run([
                'clang', '-std=c11', '-Wall', '-Werror', '-Dstatic_assert=_Static_assert',
                '-fsanitize=address,undefined', '-I' + str(out / 'src/asahi/lib'),
                '-I' + str(mesa / 'src'), *host_flags(build), '-UNDEBUG',
                str(p / 'test.c'), str(library),
                '-o', str(p / 'test'),
            ], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
