"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Two ways to lose or miss drawing in a texture which two devices share:
1. an opened texture did not count as written, so the opening device's first
   render pass (on Windows also a blit and a copy) did not load it: everything
   outside the drawn area was stored as undefined tile memory;
2. a CPU write while a batch still used the texture moved it to private storage
   (agx_shadow): the other device never saw that write or anything after it.
A swap chain's back buffer must still not be loaded by its first pass.

The import, Asahi's load decision and its CPU map path are the real code; only
the memory, the batches and the kernel are modelled here.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
ICD = ROOT / "drivers/apple-agx/windows/icd/agx_wgl_icd.cpp"
MESA = ROOT / ".local/reference/mesa/src/gallium/drivers/asahi"


def function(path, start):
    text = path.read_text()
    found = [m.start() for m in re.finditer(re.escape(start), text) if ";" not in text[m.start():text.index("{", m.start())]]
    assert len(found) == 1, (path, start, len(found))
    return text[found[0]:text.index("\n}\n", found[0]) + 3]


def between(path, start, end):
    text = path.read_text()
    assert text.count(start) == 1, start
    at = text.index(start)
    return text[at:text.index(end, at)]


def import_arguments(path):
    """The last argument (contents) of every call of the import in a file."""
    result = []
    text = re.sub(r"/\*.*?\*/", "", path.read_text(), flags=re.S)
    for match in re.finditer(r"= ?AgxWin32AsahiImportLinearColor32\((.*?)\);", text, re.S):
        result.append(match.group(1).split(",")[-1].strip())
    return result


PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define APPLE_AGX_GPUVA_WINSYS 1
typedef uint32_t APPLE_AGX_U32; typedef uint64_t APPLE_AGX_U64;
#define BITSET_TEST(x, b) (((x)[(b) / 32] >> ((b) % 32)) & 1u)
#define BITSET_SET(x, b) ((x)[(b) / 32] |= 1u << ((b) % 32))
#define PIPE_CLEAR_COLOR0 4u
#define DRM_FORMAT_MOD_LINEAR 0
#define MAX_SHADOW_BYTES (6 * 1024 * 1024)
#define MAX_TOTAL_SHADOW_BYTES (32 * 1024 * 1024)
#define AGX_DBG_NOSHADOW 1u
#define AGX_GPUVA_MAP_WRITE 1u
#define AGX_WIN32_ASAHI_FAIL(b, x) ((b)->Failed = 1)
#define perf_debug_ctx(...) ((void)0)
#define agx_resource_debug(...) ((void)0)
enum { AGX_BO_SHARED = 1, AGX_BO_WRITEBACK = 8, AGX_BO_SHAREABLE = 16 };
enum { PIPE_MAP_READ = 1, PIPE_MAP_WRITE = 2, PIPE_MAP_DISCARD_RANGE = 4, PIPE_MAP_UNSYNCHRONIZED = 8,
       PIPE_MAP_DISCARD_WHOLE_RESOURCE = 16, PIPE_RESOURCE_FLAG_MAP_PERSISTENT = 1 };
enum { PIPE_BUFFER, PIPE_TEXTURE_2D, PIPE_USAGE_DEFAULT, AIL_TILING_LINEAR };
enum { PIPE_BIND_RENDER_TARGET = 1, PIPE_BIND_SAMPLER_VIEW = 2, PIPE_BIND_SHARED = 4 };
enum pipe_format { PIPE_FORMAT_NONE, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_R8G8B8A8_UNORM };
typedef enum { AgxWin32AsahiLinearFormatBgra8Unorm, AgxWin32AsahiLinearFormatRgba8Unorm } AGX_WIN32_ASAHI_LINEAR_FORMAT;
enum { AGX_BG_EOT_NONE, AGX_BG_CLEAR, AGX_BG_LOAD, AGX_EOT_STORE };
enum { AgxWin32NativeDeviceSuccess = 0 };

struct pipe_box { int x, y, z, width, height, depth; };
struct pipe_reference { int count; };
struct pipe_screen { int unused; };
struct pipe_resource { struct pipe_reference reference; struct pipe_screen *screen; int target; enum pipe_format format;
  unsigned width0, height0, depth0, array_size, nr_samples, nr_storage_samples, bind, usage, flags, last_level; };
struct ail_layout { int tiling; enum pipe_format format; unsigned width_px, height_px, depth_px, sample_count_sa, levels;
  bool renderable, writeable_image; uint32_t linear_stride_B; uint64_t size_B, level_offsets_B[1]; };
static void ail_make_miptree(struct ail_layout *l) { l->size_B = (uint64_t)l->linear_stride_B * l->height_px; }
static uint32_t ail_get_linear_stride_B(struct ail_layout *l, unsigned level) { (void)level; return l->linear_stride_B; }
struct agx_va { uint64_t addr, size_B; };
struct agx_bo { struct agx_device *dev; unsigned flags; uint64_t size; uint32_t handle; unsigned align; int prime_fd, refcnt;
  const char *label; struct agx_va *va; uint32_t *memory; };
struct agx_device { unsigned debug; void *windows_private; };
struct util_range { unsigned start, end; };
struct agx_resource { struct pipe_resource base; struct agx_bo *bo; struct ail_layout layout; uint64_t modifier;
  unsigned data_valid[1]; struct agx_resource *separate_stencil; struct util_range valid_buffer_range; size_t shadowed_bytes; };
struct agx_context { struct { struct pipe_screen *screen; } base; int in_flight; int waits; };

typedef struct { struct { uint64_t Token, Bytes, Generation; } Transport; uint64_t Alignment; uint32_t *Memory; } AGX_WIN32_SCREEN_BUFFER;
struct backing { uint64_t ConstructionAddress, ConstructionSerial; uint32_t *Memory; };
struct buffers { uint64_t Generation; };
typedef struct { struct { int (*Associate)(void *, uint64_t, struct agx_bo *, uint64_t, void *); } Ops; void *Owner;
  struct agx_device *Native; struct buffers Buffers; int Failed, GpuvaReady, LiveBos; void *UnpublishedBo; } AGX_WIN32_ASAHI_BACKEND;
struct windows_bo { struct agx_bo Base; struct backing Backing; struct agx_va Coordinate; struct { uint64_t Va; } Gpuva; struct windows_bo *NextUnpublished;
  AGX_WIN32_ASAHI_BACKEND *Backend; int Imported; };
static int AgxWin32NativeDeviceImportBo(struct buffers *b, const AGX_WIN32_SCREEN_BUFFER *from, struct backing *to) {
  (void)b; to->Memory = from->Memory; return 0; }
static int AgxWin32NativeDeviceDestroyBo(struct buffers *b, struct backing *x) { (void)b; (void)x; return 0; }
static int gpuva_bind_pressure(AGX_WIN32_ASAHI_BACKEND *b, struct windows_bo *bo, uint64_t bytes, int low, unsigned flags) {
  (void)b; (void)bytes; (void)low; (void)flags; bo->Base.memory = bo->Backing.Memory; bo->Gpuva.Va = 0x10000; return 1; }
static void bind_refused(AGX_WIN32_ASAHI_BACKEND *b, struct windows_bo *bo) { (void)b; (void)bo; abort(); }
static void release_map(void) {}
static void bo_identity(unsigned e, const struct agx_bo *bo) { (void)e; (void)bo; }
static int handle_map_put(AGX_WIN32_ASAHI_BACKEND *b, struct windows_bo *bo) { (void)b; (void)bo; return 1; }
static int associate(void *o, uint64_t t, struct agx_bo *b, uint64_t s, void *r) { (void)o; (void)t; (void)b; (void)s; (void)r; return 1; }

static AGX_WIN32_ASAHI_BACKEND backend;
static struct agx_device device;
static struct agx_device *agx_device(struct pipe_screen *s) { (void)s; return &device; }
static struct agx_resource *agx_resource(struct pipe_resource *p) { return (struct agx_resource *)p; }
static void pipe_reference_init(struct pipe_reference *r, int n) { r->count = n; }
static void *agx_bo_map(struct agx_bo *bo) { return bo->memory; }
static struct agx_bo *agx_bo_create(struct agx_device *d, size_t bytes, unsigned align, unsigned flags, const char *label) {
  struct agx_bo *bo = calloc(1, sizeof(*bo)); (void)d; (void)align;
  bo->flags = flags; bo->label = label; bo->memory = calloc(1, bytes); return bo; }
static void agx_bo_unreference(struct agx_device *d, struct agx_bo *bo) { (void)d; (void)bo; }
static void agx_dirty_all(struct agx_context *c) { (void)c; }
static void agx_sync_writer(struct agx_context *c, struct agx_resource *r, const char *w) { (void)r; (void)w; ++c->waits; }
static void agx_sync_readers(struct agx_context *c, struct agx_resource *r, const char *w) { (void)r; (void)w; ++c->waits; c->in_flight = 0; }
static bool agx_any_batch_uses_resource(struct agx_context *c, struct agx_resource *r) { (void)r; return c->in_flight; }
static bool util_ranges_intersect(const struct util_range *r, unsigned a, unsigned b) { return r->start < b && r->end > a; }
static bool util_texrange_covers_whole_level(const struct pipe_resource *r, unsigned level, unsigned x, unsigned y, unsigned z,
                                             unsigned w, unsigned h, unsigned d) {
  (void)level; return !x && !y && !z && w == r->width0 && h == r->height0 && d == 1; }

struct surface { struct pipe_resource *texture; unsigned level; };
struct agx_batch { struct { unsigned nr_cbufs; struct surface cbufs[8]; } key; unsigned load, clear;
  struct { bool spilled[8]; } tilebuffer_layout; };
@@VALID@@
static void agx_batch_writes(struct agx_batch *b, struct agx_resource *r, unsigned level) { (void)b; BITSET_SET(r->data_valid, level); }
static void colour_loads(struct agx_batch *batch) {
@@LOADS@@
}
static int first_op(struct agx_batch *batch) {
  struct { int op[1]; } key; const bool partial_render = false; const int rt = 0;
@@OP@@
  return key.op[0];
}
@@SHADOW@@
@@MAP@@
@@KEEP@@
@@IMPORT_BO@@
@@IMPORT@@

enum { W = 64, H = 32, UNDEFINED = 0x0badbadu, A = 0xffaa0000u, B = 0xff00bb00u, C = 0xff0000ccu };
static uint32_t storage[W * H];
static struct pipe_screen screen;
static struct agx_resource *import(int contents) {
  AGX_WIN32_SCREEN_BUFFER buffer = {{7, sizeof(storage), 3}, 0x10000, storage};
  return agx_resource(AgxWin32AsahiImportLinearColor32(&screen, &buffer, W, H, W * 4, sizeof(storage),
                                                      AgxWin32AsahiLinearFormatBgra8Unorm, contents));
}
/* One render pass: the tile memory begins as the operation says and all of it is stored. */
static unsigned pass(struct agx_context *c, struct agx_resource *r, int whole, int clear, uint32_t colour) {
  struct agx_batch batch = {.key = {1, {{&r->base, 0}}}, .clear = clear ? PIPE_CLEAR_COLOR0 : 0};
  colour_loads(&batch);
  const int op = first_op(&batch);
  for (int i = 0; i < W * H; ++i) {
    const int drawn = whole || (i % W >= 8 && i % W < 24 && i / W >= 8 && i / W < 16);
    const uint32_t tile = op == AGX_BG_LOAD ? r->bo->memory[i] : op == AGX_BG_CLEAR ? 0u : UNDEFINED;
    r->bo->memory[i] = drawn ? colour : tile;
  }
  c->in_flight = 1;
  return batch.load & ~batch.clear;
}
static void cpu_write(struct agx_context *c, struct agx_resource *r, int x, unsigned usage, uint32_t value) {
  const struct pipe_box box = {x, 0, 0, 1, 1, 1};
  agx_prepare_for_map(c, r, 0, usage, &box, false);
  ((uint32_t *)agx_bo_map(r->bo))[x] = value;
  BITSET_SET(r->data_valid, 0); /* agx_transfer_unmap */
}
static void fill(uint32_t v) { for (int i = 0; i < W * H; ++i) storage[i] = v; }
static int failures;
#define EXPECT(x) do { if (!(x)) { ++failures; printf("wrong: %s\n", #x); } } while (0)

int main(void) {
  backend = (AGX_WIN32_ASAHI_BACKEND){.Native = &device, .Buffers = {3}, .GpuvaReady = 1, .Ops = {associate}};
  device.windows_private = &backend;
  const int corner = 0, inside = 8 * W + 8;
  struct agx_context c = {{&screen}, 0, 0};

  /* A drew the texture, B opens it and draws a small rectangle. */
  fill(A);
  struct agx_resource *opened = import(1);
  const unsigned opened_first = pass(&c, opened, 0, 0, B);
  EXPECT(storage[corner] == A); EXPECT(storage[inside] == B);
  /* A draws it again later: B's next pass sees that too. */
  fill(C);
  const unsigned opened_next = pass(&c, opened, 0, 0, B);
  EXPECT(storage[corner] == C);
  /* a clear needs no load */
  struct agx_resource *cleared = import(1);
  EXPECT(pass(&c, cleared, 0, 1, B) == 0);

  /* A CPU write while the GPU still uses the texture reaches the shared storage, after a wait. */
  const unsigned usages[] = {PIPE_MAP_WRITE, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE, PIPE_MAP_WRITE | PIPE_MAP_DISCARD_WHOLE_RESOURCE};
  for (int i = 0; i < 3; ++i) {
    struct agx_resource *r = import(i & 1);
    fill(A);
    (void)pass(&c, r, 1, 0, B);
    c.waits = 0;
    cpu_write(&c, r, 1 + i, usages[i], C);
    EXPECT(storage[1 + i] == C); EXPECT(r->bo->memory == storage); EXPECT(c.waits == 2);
  }

  /* A back buffer drawn whole: as before, the first pass loads nothing. */
  struct agx_resource *back = import(0);
  const unsigned back_first = pass(&c, back, 1, 0, B), back_next = pass(&c, back, 1, 0, B);
  EXPECT(back_first == 0);
  printf("load masks: opened %u %u, back buffer %u %u\n", opened_first, opened_next, back_first, back_next);
  EXPECT(opened_first == PIPE_CLEAR_COLOR0); EXPECT(opened_next == PIPE_CLEAR_COLOR0); EXPECT(back_next == PIPE_CLEAR_COLOR0);
  return failures != 0;
}
'''


class ImportKeepsContents(unittest.TestCase):
    def run_program(self, change=str):
        state = MESA / "agx_state.c"
        parts = {
            "VALID": function(MESA / "agx_state.h", "static inline bool\nagx_resource_valid("),
            "LOADS": between(state, "   for (unsigned i = 0; i < batch->key.nr_cbufs; ++i) {\n      if (batch->key.cbufs[i].texture) {\n"
                                    "         struct agx_resource *rsrc = agx_resource(batch->key.cbufs[i].texture);\n"
                                    "         unsigned level = batch->key.cbufs[i].level;\n\n         if (agx_resource_valid",
                             "   /* Set up standard sample positions */"),
            "OP": between(state, "         bool valid = (batch->load & (PIPE_CLEAR_COLOR0 << rt));", "      }\n   }\n"),
            "SHADOW": function(MESA / "agx_pipe.c", "static bool\nagx_shadow("),
            "MAP": function(MESA / "agx_pipe.c", "static void\nagx_prepare_for_map("),
            "KEEP": function(WINSYS / "agx_win32_asahi_bo.c", "static void keep_unpublished("),
            "IMPORT_BO": function(WINSYS / "agx_win32_asahi_bo.c", "struct agx_bo *AgxWin32AsahiImportBo("),
            "IMPORT": function(WINSYS / "agx_win32_asahi_scene.c", "struct pipe_resource *AgxWin32AsahiImportLinearColor32("),
        }
        program = PROGRAM
        for name, text in parts.items():
            program = program.replace("@@" + name + "@@", change(text))
        with tempfile.TemporaryDirectory() as directory:
            source, binary = Path(directory) / "import.c", Path(directory) / "import"
            source.write_text(program)
            subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare",
                            "-Wno-unused-function", "-fsanitize=address,undefined", str(source), "-o", str(binary)], check=True)
            return subprocess.run([str(binary)], capture_output=True, text=True, env={**os.environ, "ASAN_OPTIONS": "detect_leaks=0"})

    def test_shared_storage_is_loaded_and_never_moved(self):
        run = self.run_program()
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn("load masks: opened 4 4, back buffer 0 4", run.stdout)

    def test_each_half_is_needed(self):
        def changed(old, new):
            return self.run_program(lambda text: text.replace(old, new))
        unmarked = changed("if(contents) BITSET_SET", "if(contents && 0) BITSET_SET")
        self.assertIn("wrong: storage[corner] == A", unmarked.stdout)
        moved = changed("bo->Base.flags=AGX_BO_SHAREABLE;", "")
        self.assertIn("wrong: r->bo->memory == storage", moved.stdout)
        # AGX_BO_SHARED would cure both, and load every new back buffer
        shared = changed("bo->Base.flags=AGX_BO_SHAREABLE;", "bo->Base.flags=AGX_BO_SHARED;")
        self.assertIn("wrong: back_first == 0", shared.stdout)

    def test_who_loads(self):
        d3d11 = WINSYS / "agx_d3d10_windows.cpp"
        d3d12 = WINSYS / "agx_d3d12_windows.cpp"
        self.assertEqual(import_arguments(d3d11), ["contents"])
        self.assertIn("attach_presentation_render_resource(Device,record,TRUE)",
                      function(d3d11, "static HRESULT presentation_open("))
        self.assertIn("presentation_open(Device,OpenResource,RuntimeResource,FALSE,Resource)", function(d3d11, "HRESULT AgxD3d10WindowsPresentationOpen("))
        # creation: a shared texture yes; a back buffer (BIND_PRESENT or a primary) no
        self.assertIn("!(create.BindFlags & D3D10_DDI_BIND_PRESENT) && !create.pPrimaryDesc);",
                      function(d3d11, "HRESULT AgxD3d10WindowsPresentationCreate("))
        self.assertEqual(import_arguments(d3d12), ["contents", "1"])  # creation, open
        self.assertIn("const int contents = !runtime_primary && !record->Converted;",
                      function(d3d12, 'extern "C" HRESULT AgxD3d12OwnerCreatePresentationTexture('))
        self.assertEqual(import_arguments(ICD), ["0", "1"])  # own source, window surface


if __name__ == "__main__":
    unittest.main()
