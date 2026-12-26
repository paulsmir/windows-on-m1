"""EXP3286: small shader programs share a 64 KiB buffer (agx_win32_shader_code.h).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- two programs at one place, a program over the end of the buffer or off the
  128-byte alignment: the GPU runs wrong code;
- a program written into a buffer that a submission may already use;
- a buffer released while a program still runs from it, or never released
  (then the screen cannot close);
- an address or a CPU write of a program without its offset in the buffer.
The real placement function runs with the real submission counter; the real
projected linker writes and points at a program at an offset.
"""
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from g3_vidmm_replay import body
from test_d3d10_shader_fields_init import ROOT, function_body, project

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
SHARED = ROOT / 'drivers/apple-agx/shared/include'
SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-shader-pack.py'

PLACE = r'''
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "agx_win32_gpuva.h"
#include "agx_win32_shader_code.h"
#define AGX_BO_EXEC 1
#define AGX_BO_LOW_VA 2
struct agx_device { void *windows_private; };
struct agx_bo { int refcnt; size_t size; };
typedef struct { struct agx_device *Native; AGX_WIN32_GPUVA_SPACE Gpuva;
  struct agx_bo *ShaderPack; unsigned ShaderPackUsed; int ShaderPackSerial; uint64_t ShaderPackSubmissions; } AGX_WIN32_ASAHI_BACKEND;
/* tests/test_code_spares.py */
static struct agx_bo *code_spare_take(AGX_WIN32_ASAHI_BACKEND *b, const char *l) { (void)b; (void)l; return NULL; }
static int live, fail; static unsigned created;
static struct agx_bo *agx_bo_create(struct agx_device *d, size_t size, unsigned align, unsigned flags, const char *l) {
  assert(d && !align && flags == (AGX_BO_EXEC | AGX_BO_LOW_VA) && l);
  if (fail) return NULL;
  struct agx_bo *bo = calloc(1, sizeof *bo); bo->refcnt = 1; bo->size = size; ++live; ++created; return bo; }
static void agx_bo_reference(struct agx_bo *bo) { assert(bo && bo->refcnt > 0); ++bo->refcnt; }
static void agx_bo_unreference(struct agx_device *d, struct agx_bo *bo) {
  (void)d; if (bo) { assert(bo->refcnt > 0); if (!--bo->refcnt) { free(bo); --live; } } }
@@FUNCS@@
static struct agx_device dev; static AGX_WIN32_ASAHI_BACKEND b;
static struct agx_bo *place(size_t bytes, unsigned *offset) {
  *offset = 77; return AgxWin32AsahiShaderCode(&dev, bytes, "x", offset); }
static void submit(void) { /* even a refused one: its commands may have run */
  uint64_t done; assert(!AgxWin32GpuvaSubmit(&b.Gpuva, NULL, 0, NULL, 0, NULL, 0, NULL, 0, &done)); }
int main(int argc, char **argv) {
  (void)argv; unsigned at, end = 0, n = 0;
  dev.windows_private = &b; b.Native = &dev;
  /* a screen shared by threads (OpenGL): no program shares its buffer */
  { struct agx_bo *x = place(100, &at), *y = place(100, &at);
    assert(x && y && x != y && !at && !b.ShaderPack); agx_bo_unreference(&dev, x); agx_bo_unreference(&dev, y);
    assert(!live); created = 0; }
  b.ShaderPackSerial = 1;
  if (argc > 1) { /* the switch is off */
    struct agx_bo *x = place(100, &at), *y = place(100, &at);
    assert(x && y && x != y && !at && !b.ShaderPack && x->size == 100);
    agx_bo_unreference(&dev, x); agx_bo_unreference(&dev, y); assert(!live); return 0; }
  /* programs of one group never overlap, stay aligned and inside */
  static const unsigned sizes[] = {1, 128, 129, 806, 8192, 127, 4000};
  struct agx_bo *held[64], *first = NULL;
  for (;; ++n) {
    const unsigned bytes = sizes[n % 7]; struct agx_bo *bo = place(bytes, &at); assert(bo && n < 64);
    if (!first) first = bo;
    held[n] = bo;
    if (bo != first) { assert(!at && end + ((bytes + 127) & ~127u) > 65536); break; }
    assert(!(at % 128) && at >= end && at - end < 128 && at + bytes <= bo->size); end = at + bytes; }
  assert(n > 20 && created == 2 && live == 2);
  for (unsigned i = 0; i <= n; ++i) agx_bo_unreference(&dev, held[i]);
  assert(live == 1); submit();
  /* the last byte of a buffer is usable */
  for (unsigned i = 0; i < 8; ++i) { held[i] = place(8192, &at); assert(held[i] == held[0] && at == i * 8192u); }
  assert(live == 1); held[8] = place(8192, &at); assert(held[8] != held[0] && !at);
  for (unsigned i = 0; i < 9; ++i) agx_bo_unreference(&dev, held[i]);
  /* full to the last 128 bytes: one byte more than the rest goes to a new buffer */
  submit(); for (unsigned i = 0; i < 7; ++i) held[i] = place(8192, &at);
  held[7] = place(8000, &at); assert(held[7] == held[0] && at == 7 * 8192u); /* 128 bytes are left */
  held[8] = place(129, &at); assert(held[8] != held[0] && !at);
  for (unsigned i = 0; i < 9; ++i) agx_bo_unreference(&dev, held[i]);
  /* a submission closes the buffer; a program keeps it alive, nothing else */
  submit(); struct agx_bo *a = place(100, &at); assert(!at);
  submit(); struct agx_bo *c = place(100, &at); assert(c != a && !at && a->refcnt == 1 && live == 2);
  agx_bo_unreference(&dev, a); assert(live == 1);
  /* a long program has its own buffer at 0 and leaves the open one alone */
  struct agx_bo *big = place(8193, &at); assert(big != c && !at && big->size == 8193 && big->refcnt == 1);
  struct agx_bo *e = place(100, &at); assert(e == c && at == 128);
  agx_bo_unreference(&dev, big); agx_bo_unreference(&dev, c); agx_bo_unreference(&dev, e);
  assert(live == 1 && b.ShaderPack->refcnt == 1);
  /* no memory: NULL, no stale buffer, and the next call works */
  submit(); fail = 1; assert(!place(100, &at) && !b.ShaderPack && !live); fail = 0;
  a = place(100, &at); assert(a && !at); agx_bo_unreference(&dev, a);
  agx_bo_unreference(&dev, b.ShaderPack); assert(!live);
  return 0; }
'''

LINK = r'''
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a)/sizeof((a)[0]))
#define MAX2(a,b) ((a)>(b)?(a):(b))
struct agx_va { uint64_t addr; };
struct agx_device { int unused; };
struct agx_bo { struct agx_va *va; uint8_t data[4096]; };
struct agx_shader_part { struct { unsigned main_size, main_offset, nr_gprs, scratch_size; bool reads_tib,
  writes_sample_mask, disable_tri_merging, uses_base_param, uses_txf, tag_write_disable; } info; const uint8_t *binary; };
struct agx_linked_shader { struct agx_bo *bo; unsigned bo_offset; bool uses_base_param, uses_txf; uint64_t code; };
static struct agx_va va = {0x100000}; static struct agx_bo bo = {&va, {0}};
static size_t asked;
static struct agx_bo *AgxWin32AsahiShaderCode(struct agx_device *d, size_t bytes, const char *l, unsigned *offset) {
  (void)d; (void)l; asked = bytes; *offset = 384; return &bo; }
static void *agx_bo_map(struct agx_bo *b) { return b->data; }
static void agx_bo_unreference(struct agx_device *d, struct agx_bo *b) { (void)d; (void)b; abort(); }
static uint64_t agx_usc_addr(struct agx_device *d, uint64_t a) { (void)d; return a; }
@@CONSTANTS@@
static void agx_fast_link(struct agx_linked_shader *linked, struct agx_device *dev, bool fragment,
  struct agx_shader_part *main, struct agx_shader_part *prolog, struct agx_shader_part *epilog, unsigned nr_samples_shaded)
@@BODY@@
  linked->code = @@CODE@@;
  (void)nr_gprs; (void)scratch_size; (void)reads_tib; (void)writes_sample_mask; (void)fragment;
  (void)disable_tri_merging; (void)tag_write_disable;
}
int main(void) {
  uint8_t p[32], m[64], e[16]; memset(p, 1, 32); memset(m, 2, 64); memset(e, 3, 16);
  struct agx_shader_part pro = {.info = {.main_size = 32}, .binary = p},
    mid = {.info = {.main_size = 48, .main_offset = 16}, .binary = m}, epi = {.info = {.main_size = 16}, .binary = e};
  struct agx_device d = {0}; struct agx_linked_shader l = {0};
  memset(bo.data, 0xee, sizeof bo.data);
  agx_fast_link(&l, &d, true, &mid, &pro, &epi, 4);
  assert(l.bo == &bo && l.code == 0x100000 + 384 && asked > 96);
  for (unsigned i = 0; i < 384; ++i) assert(bo.data[i] == 0xee);            /* the neighbour before */
  for (size_t i = 384 + asked; i < sizeof bo.data; ++i) assert(bo.data[i] == 0xee); /* and after */
  assert(!memcmp(bo.data + 384, p, 32));
  return 0; }
'''


class ShaderPack(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='shader-pack-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.base = Path(cls.tmp.name)

    def compile(self, name, code, *more):
        source, exe = self.base / (name + '.c'), self.base / name
        source.write_text(code)
        built = subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-g', '-Wall', '-Wextra', '-Werror',
            '-DAPPLE_AGX_GPUVA_WINSYS', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
            '-I', str(WINSYS), '-I', str(SHARED), str(source), *more, '-o', str(exe)], capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr)
        return exe

    def run_exe(self, exe, *args, **env):
        base = {k: v for k, v in os.environ.items() if k != 'APPLE_AGX_SHADER_PACK'}
        ran = subprocess.run([str(exe), *args], env={**base, **env}, capture_output=True, text=True, timeout=30)
        self.assertEqual(ran.returncode, 0, ran.stderr)

    def test_placement(self):
        text = (WINSYS / 'agx_win32_asahi_bo.c').read_text()
        funcs = body(text, 'shader_pack_enabled') + '\n' + body(text, 'AgxWin32AsahiShaderCode')
        exe = self.compile('place', PLACE.replace('@@FUNCS@@', funcs), str(WINSYS / 'agx_win32_gpuva.c'))
        self.run_exe(exe)
        self.run_exe(exe, APPLE_AGX_SHADER_PACK='1')
        self.run_exe(exe, 'off', APPLE_AGX_SHADER_PACK='0')

    def test_detach_releases_the_open_buffer(self):
        text = body((WINSYS / 'agx_win32_asahi_bo.c').read_text(), 'AgxWin32AsahiDetach')
        self.assertLess(text.index('agx_bo_unreference(b->Native,b->ShaderPack); b->ShaderPack=NULL;'),
                        text.index('cache_flush(b)'))

    def test_projected_linker_and_guard(self):
        out = project(self.base / 'out')
        if out is None:
            self.skipTest('pinned Mesa source unavailable')
        # every CPU write or read of a compiled or cached program is at its offset
        for name, variable, count in (('agx_state.c', 'compiled', 1), ('agx_disk_cache.c', 'binary', 3)):
            text = (out / 'src/gallium/drivers/asahi' / name).read_text()
            self.assertNotRegex(text, r'memcpy\(mapped,|blob_copy_bytes\(blob, mapped,')
            self.assertEqual(len(re.findall(r'\(uint8_t \*\)(?:mapped|agx_bo_map\(binary->bo\)) \+ %s->bo_offset' % variable,
                                            text)), count, name)
        path = out / 'src/asahi/lib/agx_linker.c'
        text = path.read_text()
        code = text[text.index('static const uint8_t sample_loop_header'):text.index('\nvoid\nagx_fast_link')]
        function = function_body(text, 'agx_fast_link')
        address = function.split('cfg.code = ')[1].split(';')[0]
        self.run_exe(self.compile('link', LINK.replace('@@CONSTANTS@@', code)
            .replace('@@BODY@@', function.split('   agx_pack(')[0]).replace('@@CODE@@', address)))

        # A later Mesa that adds a use of the buffer's own address must stop.
        spec = importlib.util.spec_from_file_location('shader_pack', SCRIPT)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        with self.assertRaises(SystemExit):
            module.project_sources(out, ROOT, {})  # anchors are gone after the first pass
        for name, line in (('agx_state.h', 'x = cs->bo->va->addr;'),
                           ('agx_state.h', 'compiled->bo = agx_bo_create(dev, 1);')):
            fresh = self.base / ('g' + str(len(line)))
            target = fresh / 'src/gallium/drivers/asahi' / name
            target.parent.mkdir(parents=True)
            target.write_text('struct {\n   struct agx_bo *bo;\n\n   /* Uniforms the driver must push */\n};\n' + line)
            with self.assertRaisesRegex(SystemExit, 'without its offset'):
                module.project_sources(fresh, ROOT, {})


if __name__ == '__main__':
    unittest.main()
