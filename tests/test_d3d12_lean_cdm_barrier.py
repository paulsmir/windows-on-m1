"""rc101: lean CDM barriers between consecutive application dispatches
(drivers/apple-agx/mesa/winsys/agx_win32_cdm_barrier.h, projected by
mesa/scripts/native-asahi-lean-cdm-barrier.py; APPLE_AGX_D3D12_LEAN_CDM_BARRIER).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With the kill switch (exactly "0"), the CDM control stream must stay
  byte-identical to Asahi's (agx_cdm_launch + agx_cdm_barrier after every
  launch).
- By default (30.0.3047.0, EXP3098 KIT-BAR3 KEEP: unset, "1" or anything but
  "0" / "2") the stream is exactly what the EXP3098 b arms ran: every barrier
  between two consecutive application dispatches is Apple's 0x60001560, so a
  default flipped back or a different lean word changes the production
  package and fails here. _BITS (after a buffer-only writer) and _BITS_IMG
  (after a texture-path writer) both default to 0x1560 and split as Apple's
  0x160 / 0x1560 rule does when set.
- Only the barrier between two consecutive application dispatches
  may be lean; a
  precompiled kernel or compute blit on either side, an image writer before
  (mode 1), a texture reader or indirect grid after (mode 1) and the end of
  the stream all get Asahi's full word 0x600fffff.
- The shader classifier must flag every texture instruction and image access
  (bindful, bindless) and every image store or atomic.
"""
from pathlib import Path
import importlib.util
import os
import re
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT, local_tree, project
from test_d3d12_owner_allocation_failure import function

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-lean-cdm-barrier.py'
FULL, LEAN = 0x600fffff, 0x60001560
BATCH_START = 0x60000168  # rc101's first lean word, Asahi's batch-start barrier on G13G
# mode 1 on the harness sequence A B C(program 7) D E F G P7 P2 BLIT OTHER H(indirect) I
MODE1 = [LEAN, FULL, FULL, LEAN, LEAN, LEAN, FULL, FULL, FULL, FULL, FULL, LEAN, FULL]

HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wsign-compare"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wgnu-anonymous-struct"
#include "libagx_dgc.h"
#pragma clang diagnostic pop
enum {LIBAGX_COPY_UINT4 = 19, LIBAGX_COPY_UCHAR = 20};
struct agx_device {enum agx_chip chip;};
struct agx_screen_stub {struct agx_device dev;};
struct agx_context {
   struct {struct agx_screen_stub *screen;} base;
   unsigned windows_cdm_app_class, windows_cdm_launch_class;
   uint32_t windows_cdm_barriers[4];
   uint32_t windows_cdm_jobs[13];
   unsigned windows_cdm_precomp, windows_cdm_blit;
   uint32_t windows_cdm_kinds[25];
   unsigned windows_cdm_total, windows_cdm_resolve;
   unsigned windows_cdm_named;
};
struct agx_encoder {uint8_t *current, *end;};
struct agx_batch {
   struct agx_context *ctx;
   struct agx_encoder cdm;
   uint32_t *windows_cdm_lean;
   unsigned windows_cdm_lean_writer;
   unsigned windows_cdm_job_launches, windows_cdm_job_apps, windows_cdm_job_omitted;
   unsigned windows_cdm_job_blits, windows_cdm_job_others, windows_cdm_job_prog_more;
   unsigned windows_cdm_job_resolves, windows_cdm_stream_unexplained;
   unsigned windows_cdm_job_named, windows_cdm_stream_unnamed;
   unsigned windows_cdm_job_prog[4], windows_cdm_job_prog_n[4];
};
static struct agx_device *agx_device(struct agx_screen_stub *s) {return &s->dev;}
static void agx_flush_batch_for_reason(struct agx_context *c, struct agx_batch *b, const char *r)
{(void)c;(void)b;(void)r;assert(!"the harness encoder never fills");}
#define AGX_WIN32_CDM_BARRIER_NO_NIR
#include "agx_win32_cdm_barrier.h"
LAUNCH_INTERNAL
FINISH
static uint32_t stream[4096], reference[4096];
static struct agx_screen_stub screen = {{AGX_CHIP_G13G}};
static struct agx_context ctx = {{&screen}, 0, 0, {0, 0, 0, 0}, {0}, 0, 0, {0}, 0, 0, 0};
static struct agx_batch batch = {&ctx, {(uint8_t *)stream, (uint8_t *)(stream + 4096)}, NULL, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, {0}, {0}};
static char pattern[64];
static uint32_t *ref = reference;
static unsigned launches;
static unsigned next_precomp, next_blit; /* the kind of the next driver launch (LAUNCH-KINDS) */
static void launch(unsigned cls, bool indirect)
{
   ctx.windows_cdm_precomp = next_precomp;
   ctx.windows_cdm_blit = next_blit;
   struct agx_grid grid = indirect ? agx_grid_indirect(0x1500000040ull) : agx_3d(64, 1, 1);
   struct agx_workgroup wg = agx_workgroup(64, 1, 1);
   struct agx_cdm_launch_word_0_packed word;
   agx_pack(&word, CDM_LAUNCH_WORD_0, cfg) {cfg.uniform_register_count = 8;}
   /* agx_launch: the class of the application dispatch, for its final launch */
   ctx.windows_cdm_launch_class = cls;
   uint32_t *start = (uint32_t *)batch.cdm.current;
   agx_launch_internal(&batch, grid, wg, word, MESA_SHADER_COMPUTE, 0x1040 + 64 * launches);
   uint32_t *end = (uint32_t *)batch.cdm.current;
   ctx.windows_cdm_precomp = ctx.windows_cdm_blit = 0;
   assert(!ctx.windows_cdm_launch_class);
   /* B before L: a barrier written ahead of the launch; B after: behind it */
   strcat(pattern, (*start >> 29) == AGX_CDM_BLOCK_TYPE_BARRIER ? "BL" : "L");
   if ((end[-1] >> 29) == AGX_CDM_BLOCK_TYPE_BARRIER)
      strcat(pattern, "B");
   ref = agx_cdm_launch(ref, AGX_CHIP_G13G, grid, wg, word, 0x1040 + 64 * launches);
   ref = agx_cdm_barrier(ref, AGX_CHIP_G13G);
   ++launches;
}
static void driver(unsigned precomp, unsigned blit)
{
   next_precomp = precomp; next_blit = blit;
   launch(0, false);
   next_precomp = next_blit = 0;
}
/* driver buffer copies among application dispatches and other driver launches */
static int copies(void)
{
   const unsigned app = AGX_WIN32_CDM_APP;
   const unsigned memory = app | AGX_WIN32_CDM_NO_TEXTURE_READS | AGX_WIN32_CDM_NO_IMAGE_WRITES;
   launch(memory, false);                              /* 0 */
   driver(LIBAGX_COPY_UINT4 + 1, 0);                   /* 1 */
   driver(LIBAGX_COPY_UCHAR + 1, 0);                   /* 2 */
   launch(memory, false);                              /* 3 */
   driver(LIBAGX_COPY_UINT4 + 1, 0);                   /* 4 */
   launch(app | AGX_WIN32_CDM_NO_IMAGE_WRITES, false); /* 5: reads textures */
   launch(app | AGX_WIN32_CDM_NO_IMAGE_WRITES, false); /* 6: reads textures */
   driver(LIBAGX_COPY_UINT4 + 1, 0);                   /* 7 */
   driver(8, 0);                                       /* 8: another program */
   driver(LIBAGX_COPY_UINT4 + 1, 0);                   /* 9 */
   driver(0, 1);                                       /* 10: a compute blit */
   driver(LIBAGX_COPY_UINT4 + 1, 0);                   /* 11 */
   launch(memory, true);                               /* 12: indirect grid */
   launch(app | AGX_WIN32_CDM_NO_TEXTURE_READS, false); /* 13: writes images */
   driver(LIBAGX_COPY_UINT4 + 1, 0);                   /* 14 */
   agx_win32_cdm_batch_finish(&batch);
   size_t bytes = (uint8_t *)batch.cdm.current - (uint8_t *)stream;
   printf("identical %d\n", bytes == (size_t)((uint8_t *)ref - (uint8_t *)reference) &&
                            !memcmp(stream, reference, bytes));
   printf("mode %u word %u lean %u full %u\nbarriers", ctx.windows_cdm_barriers[2],
          ctx.windows_cdm_barriers[3], ctx.windows_cdm_barriers[0], ctx.windows_cdm_barriers[1]);
   for (uint32_t *w = stream; (uint8_t *)w < batch.cdm.current; ++w)
      if ((*w >> 29) == AGX_CDM_BLOCK_TYPE_BARRIER)
         printf(" %08x", *w);
   printf("\npattern %s\njobs %u %u\nkinds 0\n", pattern, batch.windows_cdm_stream_unexplained,
          ctx.windows_cdm_total);
   return 0;
}
/* CROSS-FOLD: GravityMark's first compute job as LAUNCH-KINDS counted it (EXP2872: 128 dispatches, 15 + 4 launches of
 * 16 CopyBufferRegions, 2 expansion kernels), then a job with launches nobody named. The bits go to the owner's
 * verdict as agx_win32_gpuva_batch.c sends them. */
static int kinds_of_cross(void)
{
   const char *mode = getenv("HARNESS_CROSS");
   ctx.windows_cdm_named = 1;
   for (unsigned i = 0; i < 15; ++i) driver(LIBAGX_COPY_UINT4 + 1, 0);
   for (unsigned i = 0; i < 4; ++i) driver(LIBAGX_COPY_UCHAR + 1, 0);
   launch(AGX_WIN32_CDM_APP, false); /* an application dispatch is never a named driver launch */
   ctx.windows_cdm_named = 0;
   ctx.windows_cdm_resolve = 1; driver(48, 0); ctx.windows_cdm_resolve = 0;
   ctx.windows_cdm_named = 1; driver(63, 0); driver(63, 0); ctx.windows_cdm_named = 0;
   if (!strcmp(mode, "upload")) driver(LIBAGX_COPY_UINT4 + 1, 0); /* the driver's own copy */
   agx_win32_cdm_batch_finish(&batch);
   printf("%u %u\n", batch.windows_cdm_stream_unexplained, batch.windows_cdm_stream_unnamed);
   assert(!batch.windows_cdm_job_named);
   /* the next stream of the same batch starts from zero */
   agx_win32_cdm_batch_finish(&batch);
   assert(!batch.windows_cdm_stream_unexplained && !batch.windows_cdm_stream_unnamed);
   return 0;
}
int main(void)
{
   if (getenv("HARNESS_CROSS"))
      return kinds_of_cross();
   if (getenv("HARNESS_COPIES"))
      return copies();
   const unsigned app = AGX_WIN32_CDM_APP;
   const unsigned memory = app | AGX_WIN32_CDM_NO_TEXTURE_READS | AGX_WIN32_CDM_NO_IMAGE_WRITES;
   launch(memory, false);                                /* A */
   launch(memory, false);                                /* B */
   next_precomp = 8; launch(0, false); next_precomp = 0; /* C: precompiled program 7 */
   launch(memory, false);                                /* D */
   launch(app | AGX_WIN32_CDM_NO_IMAGE_WRITES, false);   /* E: reads textures */
   launch(app | AGX_WIN32_CDM_NO_TEXTURE_READS, false);  /* F: writes images */
   launch(memory, false);                                /* G */
   next_precomp = 8; launch(0, false);                   /* program 7 again */
   next_precomp = 3; launch(0, false); next_precomp = 0; /* program 2 */
   ctx.windows_cdm_resolve = 1;                          /* of a query resolve: */
   next_blit = 1; launch(0, false); next_blit = 0;       /* a compute blit */
   ctx.windows_cdm_resolve = 0;
   assert(agx_win32_cdm_unexplained(&batch) == 3);       /* C and two programs, not the resolve */
   launch(0, false);                                     /* another driver launch (e.g. geometry) */
   launch(memory, true);                                 /* H: indirect grid */
   launch(memory, false);                                /* I */
   uint32_t *before_finish = (uint32_t *)batch.cdm.current;
   agx_win32_cdm_batch_finish(&batch);
   if ((uint32_t *)batch.cdm.current != before_finish)
      strcat(pattern, "B");
   assert(!batch.windows_cdm_lean);
   size_t bytes = (uint8_t *)batch.cdm.current - (uint8_t *)stream;
   size_t ref_bytes = (size_t)((uint8_t *)ref - (uint8_t *)reference);
   printf("identical %d\n", bytes == ref_bytes && !memcmp(stream, reference, bytes));
   printf("mode %u word %u lean %u full %u\n", ctx.windows_cdm_barriers[2],
          ctx.windows_cdm_barriers[3], ctx.windows_cdm_barriers[0], ctx.windows_cdm_barriers[1]);
   printf("barriers");
   for (uint32_t *w = stream; (uint8_t *)w < batch.cdm.current; ++w)
      if ((*w >> 29) == AGX_CDM_BLOCK_TYPE_BARRIER)
         printf(" %08x", *w);
   printf("\n");
   printf("pattern %s\n", pattern);
   printf("jobs");
   for (int i = 0; i < 13; ++i)
      printf(" %u", ctx.windows_cdm_jobs[i]);
   printf("\n");
   printf("kinds");
   for (int i = 0; i < 25; ++i)
      printf(" %u", ctx.windows_cdm_kinds[i]);
   printf("\n");
   assert(!batch.windows_cdm_job_launches && !batch.windows_cdm_job_omitted);
   /* R5 overlap: the submission hook runs after this reset and reads the latched count */
   assert(!batch.windows_cdm_job_resolves && batch.windows_cdm_stream_unexplained == 4);
   assert(ctx.windows_cdm_total == 13);
   return 0;
}
'''

CLASSIFIER = r'''
#include <assert.h>
#include <stdio.h>
#include "nir.h"
#include "nir_builder.h"
#define AGX_WIN32_CDM_BARRIER_NO_STREAM
#include "agx_win32_cdm_barrier.h"
static const nir_shader_compiler_options options = {0};
static nir_builder begin(void) {
   return nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "rc101");
}
static unsigned finish(nir_builder *b) {
   unsigned cls = agx_win32_cdm_shader_class(b->shader);
   ralloc_free(b->shader);
   return cls;
}
int main(void)
{
   glsl_type_singleton_init_or_ref();
   const unsigned none = AGX_WIN32_CDM_NO_TEXTURE_READS | AGX_WIN32_CDM_NO_IMAGE_WRITES;
   nir_builder b = begin();
   nir_def *addr = nir_imm_int64(&b, 0x1500000000ll);
   nir_build_store_global(&b, nir_build_load_global(&b, 1, 32, addr, .align_mul = 4),
                          addr, .align_mul = 4);
   nir_bindless_image_agx(&b, nir_imm_int(&b, 0)); /* a handle alone accesses nothing */
   assert(finish(&b) == none);
   b = begin();
   nir_txf(&b, nir_imm_int(&b, 0), .dim = GLSL_SAMPLER_DIM_BUF, .dest_type = nir_type_uint32);
   assert(finish(&b) == AGX_WIN32_CDM_NO_IMAGE_WRITES);
   b = begin();
   nir_def *h = nir_bindless_image_agx(&b, nir_imm_int(&b, 0));
   nir_def *c = nir_imm_ivec4(&b, 1, 0, 0, 0), *z = nir_imm_int(&b, 0);
   nir_bindless_image_load(&b, 4, 32, h, c, z, z, .image_dim = GLSL_SAMPLER_DIM_BUF);
   assert(finish(&b) == AGX_WIN32_CDM_NO_IMAGE_WRITES);
   b = begin();
   h = nir_bindless_image_agx(&b, nir_imm_int(&b, 0));
   c = nir_imm_ivec4(&b, 1, 0, 0, 0); z = nir_imm_int(&b, 0);
   nir_bindless_image_store(&b, h, c, z, nir_imm_ivec4(&b, 1, 2, 3, 4), z,
                                  .image_dim = GLSL_SAMPLER_DIM_BUF);
   assert(finish(&b) == AGX_WIN32_CDM_NO_TEXTURE_READS); /* a PBE write, no read */
   b = begin();
   h = nir_bindless_image_agx(&b, nir_imm_int(&b, 0));
   c = nir_imm_ivec4(&b, 1, 0, 0, 0); z = nir_imm_int(&b, 0);
   nir_bindless_image_atomic(&b, 32, h, c, z, nir_imm_int(&b, 1),
                                   .image_dim = GLSL_SAMPLER_DIM_BUF,
                                   .atomic_op = nir_atomic_op_iadd);
   assert(finish(&b) == 0);
   b = begin();
   nir_image_load(&b, 4, 32, nir_imm_int(&b, 0), nir_imm_ivec4(&b, 0, 0, 0, 0),
                        nir_imm_int(&b, 0), nir_imm_int(&b, 0), .image_dim = GLSL_SAMPLER_DIM_2D);
   assert(finish(&b) == AGX_WIN32_CDM_NO_IMAGE_WRITES);
   glsl_type_singleton_decref();
   puts("classifier PASS");
   return 0;
}
'''


def pack_header(directory):
    mesa = local_tree('reference', 'mesa')
    genxml = mesa / 'src/asahi/genxml'
    header = subprocess.run(['python3', str(genxml / 'gen_pack.py'), str(genxml / 'cmdbuf.xml'),
                             str(genxml / 'agx_pack_header.h')], capture_output=True, text=True, check=True)
    (Path(directory) / 'agx_pack.h').write_text(header.stdout)


@unittest.skipUnless(local_tree('reference', 'mesa') and
                     local_tree('accelerated-desktop-ad03', 'mesa-build'),
                     'pinned Mesa reference and host build not present')
class LeanCdmBarrier(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.out = project(Path(cls.tmp.name) / 'native')
        asahi = cls.out / 'src/gallium/drivers/asahi'
        cls.state = (asahi / 'agx_state.c').read_text()
        cls.header = (asahi / 'agx_state.h').read_text()
        cls.batch = (asahi / 'agx_batch.c').read_text()
        cls.pipe = (asahi / 'agx_pipe.c').read_text()

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def stream(self, value, bits=None, jobs=False, bits_img=None, extra=None):
        """The harness's barrier words, receipt and identity for one setting."""
        if not hasattr(self, '_exe'):
            mesa = local_tree('reference', 'mesa')
            d = Path(self.tmp.name) / 'harness'
            d.mkdir(exist_ok=True)
            pack_header(d)
            internal = function(self.state, 'static void\nagx_launch_internal(')
            finish = function(self.state, 'void\nagx_win32_cdm_batch_finish(')
            (d / 't.c').write_text(HARNESS.replace('LAUNCH_INTERNAL', internal).replace('FINISH', finish))
            exe = d / 't'
            r = subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                                '-Wno-c23-extensions', '-Wno-unused-parameter',
                                '-fsanitize=address,undefined', '-DHAVE_PTHREAD=1', '-DHAVE_TIMESPEC_GET=1',
                                '-DHAVE_STRUCT_TIMESPEC=1', '-I', str(d), '-I', str(WINSYS),
                                '-I', str(mesa / 'src/asahi/libagx'), '-I', str(mesa / 'src'),
                                '-I', str(mesa / 'include'), '-I', str(mesa / 'src/asahi/genxml'),
                                str(d / 't.c'), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-4000:])
            type(self)._exe = exe
        env = {k: v for k, v in os.environ.items()
               if not k.startswith('APPLE_AGX_D3D12_LEAN_CDM_') and k != 'APPLE_AGX_D3D12_CDM_JOB_RECEIPT'}
        if jobs:
            env['APPLE_AGX_D3D12_CDM_JOB_RECEIPT'] = jobs if isinstance(jobs, str) else '1'
        if value is not None:
            env['APPLE_AGX_D3D12_LEAN_CDM_BARRIER'] = value
        if bits is not None:
            env['APPLE_AGX_D3D12_LEAN_CDM_BITS'] = bits
        if bits_img is not None:
            env['APPLE_AGX_D3D12_LEAN_CDM_BITS_IMG'] = bits_img
        # the stream before EXP3260 unless a test names the switches (None = unset, the default)
        env.update(APPLE_AGX_D3D12_LEAN_CDM_COPY='0', APPLE_AGX_D3D12_LEAN_CDM_SPLIT='0')
        for name, word in (extra or {}).items():
            env.pop(name, None)
            if word is not None:
                env[name] = word
        r = subprocess.run([str(self._exe)], capture_output=True, text=True, env=env)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        lines = r.stdout.splitlines()
        identical = lines[0] == 'identical 1'
        receipt = tuple(map(int, re.findall(r'\d+', lines[1])))
        words = [int(w, 16) for w in lines[2].split()[1:]]
        self.last_pattern = lines[3].split()[1]
        self.last_jobs = tuple(map(int, lines[4].split()[1:]))
        self.last_kinds = tuple(map(int, lines[5].split()[1:]))
        return identical, receipt, words

    def test_kill_switch_is_byte_identical(self):
        """Exactly "0": Asahi's stream, byte for byte, and a full barrier after
        every launch, whatever the bits overrides."""
        for bits in (None, '0x168', '0x160'):
            for bits_img in (None, '0x160'):
                with self.subTest(bits=bits, bits_img=bits_img):
                    identical, receipt, words = self.stream('0', bits, bits_img=bits_img)
                    self.assertTrue(identical)
                    self.assertEqual(words, [FULL] * 13)
                    self.assertEqual(receipt, (0, 0, 0, 13))
                    self.assertEqual(self.last_pattern, 'LB' * 13)
                    self.assertEqual(self.last_jobs, (0,) * 13, 'no job receipt unless asked')

    def test_default_is_the_measured_mode(self):
        """Unset, "1" or anything but exactly "0" / "2": the EXP3098 b arms'
        stream (mode 1, every application pair 0x60001560, driver launches and
        the stream end full) - the same words as the explicit b environment."""
        b_arms = self.stream('1', '0x1560')
        self.assertEqual(b_arms[1:], (False, (1, LEAN, 5, 8), MODE1)[1:])
        for value in (None, '', '1', '3', '4', '12', '3 ', '1 ', '0 ', 'on'):
            with self.subTest(value=value):
                self.assertEqual(self.stream(value), b_arms)
                self.assertEqual(self.last_pattern, 'LB' * 13)
                self.assertEqual(self.last_jobs, (0,) * 13, 'no job receipt unless asked')

    def test_mode3_is_closed(self):
        """BAR1 is closed (EXP2862: mode 3 hung the GPU, TDR -> 0x116): "3" in the
        environment must read as the default - a barrier word at every
        position, the stream identical to the unset case, with or without a
        bits override - so no process environment can reach the omitting mode
        again."""
        closed = self.stream('3', jobs=True)
        self.assertEqual(len(closed[2]), 13, 'a barrier after every launch')
        self.assertEqual(self.last_jobs[2], 0, 'nothing omitted')
        self.assertEqual(closed, self.stream(None, jobs=True))
        self.assertEqual(self.stream('3', '0x168'), self.stream(None, '0x168'))

    def test_unnamed_launches_of_a_folded_job(self):
        """CROSS-FOLD: the expansion kernels and CopyBufferRegions of GravityMark's first compute job must not count
        as unnamed (the cross lead then refused every frame), the driver's own copy must, and the R5 proof's count
        keeps all of them."""
        self.stream(None)  # builds the harness
        for mode, expected in (('frame', '21 0'), ('upload', '22 1')):
            r = subprocess.run([str(self._exe)], capture_output=True, text=True,
                               env={**os.environ, 'HARNESS_CROSS': mode})
            self.assertEqual((r.returncode, r.stdout.strip()), (0, expected), r.stderr[-2000:])
        emit = (WINSYS / 'agx_win32_indirect_stream_emit.h').read_text()
        launches = emit[emit.index('ctx->windows_cdm_named = 1;'):emit.index('ctx->windows_cdm_named = 0;')]
        self.assertNotIn('return', launches)

    def test_job_receipt(self):
        """APPLE_AGX_D3D12_CDM_JOB_RECEIPT=1: one job of 9 launches, 8 of
        them application dispatches, with its omitted barriers; any other
        value keeps the receipt off. The stream itself does not change."""
        for mode, omitted in ((None, 0), ('1', 0), ('3', 0)):  # '3' is closed: nothing omitted
            with self.subTest(mode=mode):
                plain = self.stream(mode)
                with_receipt = self.stream(mode, jobs=True)
                self.assertEqual(plain, with_receipt)
                self.assertEqual(self.last_jobs, (1, (13 << 16) | 8, omitted) + (0,) * 10)
                # LAUNCH-KINDS: 5 driver launches - program 7 twice, program 2 once, one blit, one other
                self.assertEqual(self.last_kinds, (1, (13 << 16) | 8, (1 << 20) | 1, (7 << 16) | 2, (2 << 16) | 1, 0, 0)
                                 + (0,) * 18)
        for value in ('0', '11', 'yes'):
            with self.subTest(value=value):
                self.stream('3', jobs=value)
                self.assertEqual(self.last_jobs, (0,) * 13)
                self.assertEqual(self.last_kinds, (0,) * 25)

    def test_mode1_lean_between_any_application_dispatches(self):
        """Only the precompiled launch (both sides) and the stream end keep
        the full barrier."""
        identical, receipt, words = self.stream('1')
        self.assertFalse(identical)
        self.assertEqual(words, MODE1)
        self.assertEqual(receipt, (1, LEAN, 5, 8))

    def test_mode2_lean_only_between_memory_dispatches(self):
        """A-B lean; B-C (precomp), C-D, D-E (texture reader) full; E-F
        lean (E writes no image, F reads no texture); F-G full (F writes
        images); G-H full (indirect grid); H-I lean; I full (stream end)."""
        identical, receipt, words = self.stream('2')
        self.assertFalse(identical)
        self.assertEqual(words, [LEAN, FULL, FULL, FULL, LEAN, FULL, FULL, FULL, FULL, FULL, FULL, LEAN, FULL])
        self.assertEqual(receipt, (2, LEAN, 3, 10))

    def test_bits_override_bisects_the_lean_word(self):
        """APPLE_AGX_D3D12_LEAN_CDM_BITS / _BITS_IMG replace bits 0..19 of the
        lean word only: both 0xfffff give back Asahi's stream; invalid values
        keep the default lean word."""
        identical, receipt, words = self.stream('1', '0xfffff', bits_img='0xfffff')
        self.assertTrue(identical)
        self.assertEqual(receipt, (1, FULL, 5, 8))
        identical, receipt, words = self.stream(None, '0xfffff', bits_img='0xfffff')
        self.assertTrue(identical)
        identical, receipt, words = self.stream('1', '0x16f', bits_img='0x16f')
        self.assertEqual(words, [0x6000016f if w == LEAN else w for w in MODE1])
        identical, receipt, words = self.stream('2', '367')
        self.assertEqual(words[0], 0x6000016f)
        for bits in ('0x100000', 'zz', '', '0x168 ', '-1'):
            with self.subTest(bits=bits):
                identical, receipt, words = self.stream('1', bits, bits_img=bits)
                self.assertEqual(words, MODE1)

    def test_img_split_follows_the_writer(self):
        """Apple's split (follow-up arm, not the default): _BITS after a
        buffer-only writer (A, D, H of the harness), _BITS_IMG after a writer
        that read a texture (E) or wrote an image (F)."""
        buffer_pairs, image_pairs = (0, 3, 11), (4, 5)
        identical, receipt, words = self.stream(None, '0x160')
        self.assertEqual([words[i] for i in buffer_pairs], [0x60000160] * 3)
        self.assertEqual([words[i] for i in image_pairs], [LEAN] * 2)
        self.assertEqual([w for i, w in enumerate(words) if i not in buffer_pairs + image_pairs],
                         [FULL] * 8)
        self.assertEqual(receipt, (1, 0x60000160, 5, 8), 'the last lean word written (after I)')
        identical, receipt, words = self.stream(None, bits_img='0x160')
        self.assertEqual([words[i] for i in buffer_pairs], [LEAN] * 3)
        self.assertEqual([words[i] for i in image_pairs], [0x60000160] * 2)

    COPY = {'HARNESS_COPIES': '1', 'APPLE_AGX_D3D12_LEAN_CDM_COPY': '1'}
    SPLIT = {'HARNESS_COPIES': '1', 'APPLE_AGX_D3D12_LEAN_CDM_SPLIT': '1'}

    def test_copy_switch_reaches_only_buffer_copies(self):
        """LEAN_CDM_COPY: a driver buffer copy is lean towards application
        dispatches and copies, never towards another driver launch (8, 10) or
        at the stream end (14); it stays a driver launch in the counters."""
        F, L = FULL, LEAN
        off = [F, F, F, F, F, L, F, F, F, F, F, F, L, F, F]
        self.assertEqual(self.stream(None, extra={'HARNESS_COPIES': '1'}), (False, (1, LEAN, 2, 13), off))
        self.assertEqual(self.last_jobs, (9, 15))
        both = self.stream(None, extra={**self.COPY, **self.SPLIT})
        for value in (None, '', '00', '0 ', 'off'):
            with self.subTest(value=value):
                self.assertEqual(self.stream(None, extra={'HARNESS_COPIES': '1', 'APPLE_AGX_D3D12_LEAN_CDM_COPY': value,
                                                          'APPLE_AGX_D3D12_LEAN_CDM_SPLIT': value}), both)
        self.assertEqual(self.stream(None, extra=self.COPY),
                         (False, (0x101, LEAN, 10, 5), [L, L, L, L, L, L, L, F, F, F, F, L, L, L, F]))
        self.assertEqual(self.last_jobs, (9, 15), 'copies are still driver launches')

    def test_split_word_needs_both_sides_off_the_texture_path(self):
        """LEAN_CDM_SPLIT: 0x60000160 only after a buffer-only launch AND
        before one that reads no texture (4: a copy, then a texture reader;
        13: an image writer, then a copy: both keep the wider word)."""
        F, L, N = FULL, LEAN, 0x60000160
        self.assertEqual(self.stream(None, extra={**self.COPY, **self.SPLIT}),
                         (False, (0x301, L, (6 << 16) | 10, 5), [N, N, N, N, L, L, L, F, F, F, F, N, N, L, F]))
        self.assertEqual(self.stream(None, extra=self.SPLIT)[2], [F, F, F, F, F, L, F, F, F, F, F, F, N, F, F])
        # the first sequence: A-B, F writes images, H-I; D's reader E reads textures
        identical, receipt, words = self.stream(None, extra={'APPLE_AGX_D3D12_LEAN_CDM_SPLIT': '1'})
        self.assertEqual(words, [N if i in (0, 11) else w for i, w in enumerate(MODE1)])

    def test_kill_switch_wins_over_copy_and_split(self):
        """Mode 0 stays Asahi's stream byte for byte; mode 2 does not learn
        about copies."""
        both = {**self.COPY, **self.SPLIT}
        self.assertEqual(self.stream('0', extra=both), (True, (0, 0, 0, 15), [FULL] * 15))
        self.assertEqual(self.stream('2', extra=both), self.stream('2', extra={'HARNESS_COPIES': '1'}))

    def test_lean_word_is_the_batch_start_barrier(self):
        """rc101's lean word was the one Asahi already emits at the start of
        every G13G compute batch (agx_batch_init_state); the promoted word
        drops its USC invalidate and adds bits 10 and 12 (Apple's)."""
        init = function(self.state, 'void\nagx_batch_init_state(')
        block = init[init.index('agx_push(out, CDM_BARRIER, cfg) {'):]
        block = block[:block.index('return;')]
        for field in ('cfg.usc_cache_inval = true;', 'cfg.unk_5 = true;', 'cfg.unk_6 = true;',
                      'cfg.unk_8 = true;'):
            self.assertIn(field, block)
        self.assertEqual(BATCH_START, (3 << 29) | (1 << 3) | (1 << 5) | (1 << 6) | (1 << 8))
        # the promoted word is Apple's: bits 5, 6, 8, 10, 12 and no USC invalidate (bit 3)
        self.assertEqual(LEAN, (3 << 29) | (1 << 5) | (1 << 6) | (1 << 8) | (1 << 10) | (1 << 12))

    def test_projection_placement(self):
        """Only agx_launch's final launch carries the class, which only
        agx_launch_grid sets, never for a compute blit; the batch init
        clears the provisional barrier; agx_flush_compute writes the full
        barrier before the terminator; new fields are appended."""
        launch = function(self.state, 'void\nagx_launch(')
        self.assertTrue(launch.rstrip().endswith(
            'ctx->windows_cdm_launch_class = ctx->windows_cdm_app_class;\n'
            '   agx_launch_internal(batch, grid, wg, launch, stage, usc);\n'
            '   ctx->windows_cdm_launch_class = 0;\n}'))
        grid = function(self.state[self.state.index('static void\nagx_launch_grid('):],
                        'static void\nagx_launch_grid(')
        self.assertIn('ctx->windows_cdm_app_class = ctx->compute_blitter.active ? 0u :\n'
                      '      AGX_WIN32_CDM_APP | uncompiled->info.windows_cdm_class;\n'
                      '   ctx->windows_cdm_blit = ctx->compute_blitter.active ? 1u : 0u;\n'
                      '   agx_launch(batch, grid, wg, cs, NULL, MESA_SHADER_COMPUTE,', grid)
        self.assertIn('   ctx->windows_cdm_blit = 0;', grid)
        precomp_fn = function(self.state, 'void\nagx_launch_precomp(')
        self.assertIn('   batch->ctx->windows_cdm_precomp = (unsigned)program + 1u;\n'
                      '   agx_launch_internal(batch, grid, cs->b.workgroup, cs->b.launch,\n'
                      '                       MESA_SHADER_COMPUTE, usc);\n'
                      '   batch->ctx->windows_cdm_precomp = 0;', precomp_fn)
        self.assertIn('   ctx->windows_cdm_app_class = 0;', grid)
        self.assertEqual(self.state.count('ctx->windows_cdm_app_class ='), 2)
        precomp = function(self.state, 'void\nagx_launch_precomp(')
        self.assertEqual(precomp.count('windows_cdm'), 2, 'only the LAUNCH-KINDS program tag')
        self.assertEqual(self.state.count('agx_cdm_barrier(out, dev->chip)'), 0,
                         'every launch barrier goes through agx_win32_cdm_after_launch')
        # The passes are in a function of their own since the pass store. A hit
        # runs none of them: the class must come back with info from the record.
        line = 'so->info.windows_cdm_class = agx_win32_cdm_shader_class(nir);'
        shader = function(self.state, 'static void\nagx_win32_shader_passes(')
        self.assertEqual((shader.count(line), self.state.count(line)), (1, 1))
        uncompiled = self.header[self.header.index('\nstruct agx_uncompiled_shader {'):]
        info = uncompiled[:uncompiled.index('} info;')]
        self.assertIn('unsigned windows_cdm_class;', info[info.rindex('struct'):])
        for name, copy in (('fill', 'memcpy(record->info, &so->info, sizeof(record->info));'),
                           ('apply', 'memcpy(&so->info, record->info, sizeof(so->info));')):
            body = function(self.state, 'static void\nagx_win32_pass_record_%s(' % name)
            self.assertEqual(body.count(copy), 1, name)
        self.assertIn('uint8_t info[sizeof(((struct agx_uncompiled_shader *)0)->info)];', self.state)
        create = function(self.state, 'static void\nagx_shader_initialize(')
        self.assertIn('agx_win32_pass_record_apply(so, &record);', create)
        init = function(self.batch, 'void\nagx_batch_init(')
        self.assertIn('batch->windows_cdm_lean = NULL;', init)
        for field in ('launches', 'apps', 'omitted'):
            self.assertIn('batch->windows_cdm_job_%s = 0;' % field, init)
        self.assertIn('batch->windows_cdm_job_resolves = batch->windows_cdm_stream_unexplained = 0;', init)
        self.assertIn('batch->windows_cdm_job_named = batch->windows_cdm_stream_unnamed = 0;', init)
        flush = function(self.pipe, 'static void\nagx_flush_compute(')
        self.assertLess(flush.index('agx_win32_cdm_batch_finish(batch);'),
                        flush.index('CDM_STREAM_TERMINATE'))
        batch = self.header[self.header.index('struct agx_batch {'):]
        batch = batch[:batch.index('\n};')]
        self.assertTrue(batch.endswith('unsigned windows_cdm_job_prog[4], windows_cdm_job_prog_n[4];'))
        context = self.header[self.header.index('\nstruct agx_context {'):]
        context = context[:context.index('\n};')]
        self.assertTrue(context.endswith('unsigned windows_cdm_named;'))
        self.assertIn('#define AGX_WIN32_CDM_KIND_WORDS (1 + AGX_WIN32_CDM_KIND_JOB_WORDS * AGX_WIN32_CDM_KIND_SLOTS)',
                      (WINSYS / 'agx_win32_cdm_barrier.h').read_text())
        barrier_h = (WINSYS / 'agx_win32_cdm_barrier.h').read_text()
        self.assertIn('#define AGX_WIN32_CDM_JOB_SLOTS 6', barrier_h)
        self.assertIn('#define AGX_WIN32_CDM_JOB_WORDS (1 + 2 * AGX_WIN32_CDM_JOB_SLOTS)', barrier_h)
        self.assertIn('void agx_win32_cdm_batch_finish(struct agx_batch *batch);', self.header)

    def test_projection_is_idempotent_guarded(self):
        """A second projection over projected sources must refuse."""
        spec = importlib.util.spec_from_file_location('lean_cdm_again', SCRIPT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        for path, transform in module.FILES.items():
            with self.subTest(path=path):
                with self.assertRaises(RuntimeError):
                    transform((self.out / path).read_text())

    def test_shader_classifier(self):
        """Texture instructions and image accesses other than plain stores
        are texture reads; image stores and atomics are image writes; plain
        memory and the bindless handle producer are neither."""
        from test_dxbc_to_nir import host_flags, HOST_LIBS, BREW_LINK
        from test_dxil_to_nir import MESA_LIBS
        build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        mesa = local_tree('reference', 'mesa')
        d = Path(self.tmp.name) / 'classifier'
        d.mkdir(exist_ok=True)
        (d / 'c.c').write_text(CLASSIFIER)
        libs = [str(build / p) for p in MESA_LIBS]
        r = subprocess.run(['clang', '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function',
                            *host_flags(build), '-I', str(WINSYS), '-I', str(mesa / 'src'),
                            '-I', str(build / 'src'), str(d / 'c.c'), '-o', str(d / 'c'), *libs,
                            '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread', *HOST_LIBS,
                            *BREW_LINK], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-4000:])
        r = subprocess.run([str(d / 'c')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('classifier PASS', r.stdout)

    def test_projected_pipe_unit_declares_the_finish(self):
        """agx_pipe.c calls a function injected into agx_state.c: it must be
        declared through agx_state.h (implicit declarations are build
        errors on the Windows toolchain)."""
        from test_dxbc_to_nir import host_flags
        from test_d3d12_indirect_stream import WINSYS as winsys
        mesa = local_tree('reference', 'mesa')
        build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        p = Path(self.tmp.name) / 'pipe'
        p.mkdir(exist_ok=True)
        (p / 'xf86drm.h').write_text('#pragma once\nint drmSyncobjImportSyncFile(int, unsigned, int);\n')
        includes = [p, self.out / 'src', self.out / 'include', self.out / 'include/drm-uapi',
                    self.out / 'src/asahi/lib', self.out / 'src/asahi/libagx', self.out / 'src/asahi/layout',
                    self.out / 'src/asahi/compiler', self.out / 'src/gallium/drivers/asahi',
                    build / 'src/asahi', build / 'src/asahi/genxml', build / 'src/asahi/libagx',
                    build / 'src/poly', build / 'src/compiler/nir', mesa / 'src/gallium/auxiliary',
                    mesa / 'src/gallium/include', mesa / 'src/virtio/vdrm', winsys,
                    ROOT / 'drivers/apple-agx/shared/include']
        r = subprocess.run(['clang', '-std=c11', '-DAPPLE_AGX_GPUVA_WINSYS', '-Wno-c23-extensions',
                            '-Werror=implicit-function-declaration', '-include', str(p / 'xf86drm.h'),
                            *['-I' + str(i) for i in includes], *host_flags(build), '-fsyntax-only',
                            str(self.out / 'src/gallium/drivers/asahi/agx_pipe.c')],
                           capture_output=True, text=True)
        # agx_pipe.c has unrelated host-only gaps (_strnicmp, renderonly);
        # none may involve this projection.
        self.assertNotIn('agx_win32_cdm', r.stderr)
        self.assertNotIn('windows_cdm', r.stderr)
        self.assertNotIn('fatal error', r.stderr)


if __name__ == '__main__':
    unittest.main()
