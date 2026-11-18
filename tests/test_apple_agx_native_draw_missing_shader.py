"""EXP2733 A2: a draw or dispatch with a missing shader faults the context.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? EXP2733 arm A2: the kernel
refused a shader EXECUTABLE buffer (class 2, LOW_VA|EXEC, 64 KiB); the
patched agx_compile_nir returned NULL, agx_create_shader_state deleted the
shader and returned NULL without faulting (correctly: the D3D12 owner turns
an application PSO's NULL into E_OUTOFMEMORY), and u_blitter
(blitter_get_fs_texfetch_col -> bind_fs_state(pipe, NULL)) bound the NULL
fragment shader unchecked and drew. The draw body dereferenced
ctx->stage[MESA_SHADER_FRAGMENT].shader in agx_assign_uvs: access violation.

Invariants (class C: a refused creation ends in the checked faulted-context
path, never in a crash):
- the native draw wrapper refuses a draw whose vertex or fragment stage is
  unbound before the render condition, the batch and the body, and marks the
  context through AgxWin32AsahiMarkContextFault with its own site code
  (43 vertex, 44 fragment); nothing else is emitted;
- a D3D no-op draw (count 0) with a missing shader stays a no-op;
- the DrawAuto path, which calls the body directly, is guarded too;
- agx_launch_grid refuses an unbound compute shader (site 45) before the
  compute batch and before uncompiled->variants;
- a refused passthrough GS creation (agx_get_passthrough_gs) is neither
  dereferenced nor cached, and the draw faults (site 46) before binding it.

Kinds: the wrapper test is behavioural (the generator's wrapper text compiled
on the host with ASan/UBSan); the compute/passthrough test is a projection of
the pinned agx_state.c (skipped without .local/reference/mesa; point
AGX_LOCAL_TREE at a .local that holds it) plus a source-contract check that
project_sources applies it.
"""
from pathlib import Path
import importlib.util
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
GENERATOR = ROOT / "drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py"


def local_tree(*parts):
    candidates = [Path(os.environ[v]) for v in ("AGX_LOCAL_TREE",) if v in os.environ]
    candidates += [ROOT / ".local", ROOT.parents[1] / ".local"]
    for base in candidates:
        path = base.joinpath(*parts)
        if path.exists():
            return path
    return None


def generator_module():
    spec = importlib.util.spec_from_file_location("native_asahi_batch_lifecycle", GENERATOR)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def wrapper_source():
    match = re.search(r"wrapper=signature\+'''(\{.*?\n\})\n'''", GENERATOR.read_text(), re.S)
    if not match:
        raise AssertionError("native draw wrapper not found")
    return match.group(1)


PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#define unlikely(x) (x)
enum { MESA_SHADER_VERTEX, MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
       MESA_SHADER_GEOMETRY, MESA_SHADER_FRAGMENT, MESA_SHADER_COMPUTE,
       MESA_SHADER_STAGES };
struct pipe_screen { int unused; };
struct pipe_context { struct pipe_screen *screen; };
struct agx_device { int unused; };
static struct agx_device the_device;
static struct agx_device *agx_device(struct pipe_screen *s) { (void)s; return &the_device; }
static void AgxWin32AsahiPublishPages(struct agx_device *d) { (void)d; }
struct pipe_draw_info { unsigned instance_count; };
struct pipe_draw_indirect_info { bool count_from_stream_output; };
struct pipe_draw_start_count_bias { unsigned start, count; int index_bias; };
struct agx_uncompiled_shader { unsigned inputs_flat_shaded; };
struct agx_stage { struct agx_uncompiled_shader *shader; };
struct agx_batch { int entered; };
struct agx_context { struct pipe_context base; int (*windows_draw_bindings)(void *); void *windows_draw_bindings_data; bool any_faults; struct agx_batch *batch;
                     struct agx_stage stage[MESA_SHADER_STAGES]; };
static struct agx_batch the_batch;
static unsigned gets, bodies, leaves, conditions, allowed, faults, first_site, sink;
static struct agx_context *agx_context(struct pipe_context *p) { return (struct agx_context *)p; }
static struct agx_batch *agx_get_batch(struct agx_context *ctx) { (void)ctx; ++gets; return &the_batch; }
static void AgxWin32AsahiBatchTraceDraw(struct agx_context *c, struct agx_batch *b, unsigned p) { (void)c; (void)b; (void)p; }
static void agx_legalize_feedback_loops(struct agx_context *ctx) { (void)ctx; }
static void agx_legalize_xfb(struct agx_context *ctx) { (void)ctx; }
static bool agx_render_condition_check(struct agx_context *ctx) { (void)ctx; ++conditions; return true; }
/* Mirrors agx_win32_gpuva_batch.c: the first site is the receipt's. */
static void AgxWin32AsahiMarkContextFault(struct agx_context *ctx, unsigned site) {
  if (!ctx->any_faults) first_site = site;
  ctx->any_faults = true; ++faults;
}
static int AgxWin32AsahiBatchDrawAllowed(struct agx_context *ctx, const struct pipe_draw_info *info,
    unsigned drawid, const struct pipe_draw_indirect_info *indirect,
    const struct pipe_draw_start_count_bias *draws, unsigned count) {
  (void)drawid; (void)indirect; ++allowed;
  return ctx && !ctx->any_faults && info && draws && count && info->instance_count;
}
static int AgxWin32AsahiBatchDrawRefused(struct agx_context *ctx, const struct pipe_draw_info *info,
    const struct pipe_draw_indirect_info *indirect, const struct pipe_draw_start_count_bias *draws,
    unsigned count) {
  (void)ctx; (void)info; (void)indirect; (void)draws; (void)count; return 1;
}
static int AgxWin32AsahiBatchPrepareDraw(struct agx_batch *b, const struct pipe_draw_info *info,
    const struct pipe_draw_indirect_info *indirect, const struct pipe_draw_start_count_bias *draw) {
  (void)b; (void)indirect; return info && draw;
}
static int AgxWin32AsahiBatchEnter(struct agx_batch *b) { if (b->entered) return 0; b->entered = 1; return 1; }
static int AgxWin32AsahiBatchLeave(struct agx_batch *b) { if (!b->entered) return 0; b->entered = 0; ++leaves; return 1; }
/* The pinned body dereferences both stages unconditionally
 * (agx_needs_passthrough_gs last_vtx, agx_update_vs/fs, agx_assign_uvs). */
static void agx_draw_vbo_windows_body(struct pipe_context *p, const struct pipe_draw_info *i, unsigned d,
    const struct pipe_draw_indirect_info *ind, const struct pipe_draw_start_count_bias *dr, unsigned n) {
  struct agx_context *ctx = agx_context(p);
  (void)i; (void)d; (void)ind; (void)dr; (void)n;
  sink += ctx->stage[MESA_SHADER_VERTEX].shader->inputs_flat_shaded;
  sink += ctx->stage[MESA_SHADER_FRAGMENT].shader->inputs_flat_shaded;
  ++bodies;
}
static void agx_draw_vbo(struct pipe_context *pctx, const struct pipe_draw_info *info,
             unsigned drawid_offset,
             const struct pipe_draw_indirect_info *indirect,
             const struct pipe_draw_start_count_bias *draws, unsigned num_draws)
@@WRAPPER@@
int main(void) {
  struct pipe_screen screen = {0};
  struct agx_uncompiled_shader vs = {1}, fs = {2};
  struct agx_context ctx = {0}; ctx.base.screen = &screen;
  struct pipe_draw_info info = {.instance_count = 1};
  struct pipe_draw_start_count_bias zero = {0, 0, 0}, six = {0, 6, 0};
  struct pipe_draw_indirect_info xfb = {true};
  ctx.stage[MESA_SHADER_VERTEX].shader = &vs;
  ctx.stage[MESA_SHADER_FRAGMENT].shader = &fs;
  agx_draw_vbo(&ctx.base, &info, 0, NULL, &six, 1);
  assert(!ctx.any_faults && gets == 1 && bodies == 1 && leaves == 1 && sink == 3);
  /* u_blitter bound the refused (NULL) fragment shader. A D3D no-op draw is
   * still a no-op; a real draw faults with the fragment site and touches no
   * render condition, gate, batch or body. */
  ctx.stage[MESA_SHADER_FRAGMENT].shader = NULL;
  agx_draw_vbo(&ctx.base, &info, 0, NULL, &zero, 1);
  assert(!ctx.any_faults && faults == 0);
  unsigned c0 = conditions, a0 = allowed;
  agx_draw_vbo(&ctx.base, &info, 0, NULL, &six, 1);
  assert(ctx.any_faults && faults == 1 && first_site == 44u);
  assert(conditions == c0 && allowed == a0 && gets == 1 && bodies == 1 && !the_batch.entered);
  /* The DrawAuto path calls the body directly: it is guarded too. */
  ctx.any_faults = false; first_site = 0;
  agx_draw_vbo(&ctx.base, &info, 0, &xfb, &six, 1);
  assert(ctx.any_faults && faults == 2 && first_site == 44u && bodies == 1);
  /* A missing vertex shader has its own site. */
  ctx.any_faults = false; first_site = 0;
  ctx.stage[MESA_SHADER_FRAGMENT].shader = &fs;
  ctx.stage[MESA_SHADER_VERTEX].shader = NULL;
  agx_draw_vbo(&ctx.base, &info, 0, NULL, &six, 1);
  assert(ctx.any_faults && faults == 3 && first_site == 43u && gets == 1 && bodies == 1);
  return 0;
}
'''


class NativeDrawMissingShaderTests(unittest.TestCase):
    def test_draw_with_a_missing_shader_faults_instead_of_crashing(self):
        program = PROGRAM.replace("@@WRAPPER@@", wrapper_source())
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "missing_shader.c"
            exe = Path(directory) / "missing_shader"
            path.write_text(program)
            build = subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                                    "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                                    str(path), "-o", str(exe)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            ran = subprocess.run([str(exe)], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_guard_precedes_every_stage_use_in_the_wrapper(self):
        wrapper = wrapper_source()
        vertex = wrapper.index("if (unlikely(!ctx->stage[MESA_SHADER_VERTEX].shader)) {\n"
                               "      AgxWin32AsahiMarkContextFault(ctx, 43u);\n      return;\n   }")
        fragment = wrapper.index("if (unlikely(!ctx->stage[MESA_SHADER_FRAGMENT].shader)) {\n"
                                 "      AgxWin32AsahiMarkContextFault(ctx, 44u);\n      return;\n   }")
        for later in ("agx_render_condition_check(ctx)", "agx_draw_vbo_windows_body(",
                      "AgxWin32AsahiBatchDrawAllowed(", "agx_get_batch(ctx)"):
            self.assertLess(max(vertex, fragment), wrapper.index(later), later)
        source = GENERATOR.read_text()
        self.assertEqual(source.count("MarkContextFault(ctx, 43u)"), 1)
        self.assertEqual(source.count("MarkContextFault(ctx, 44u)"), 1)

    def test_compute_and_passthrough_gs_refusals_are_checked(self):
        source = GENERATOR.read_text()
        self.assertIn("s=project_missing_shader_guards(s)", source)
        state = local_tree("reference", "mesa", "src", "gallium", "drivers", "asahi", "agx_state.c")
        if not state:
            self.skipTest("pinned Mesa reference tree unavailable (set AGX_LOCAL_TREE)")
        module = generator_module()
        projected = module.project_missing_shader_guards(state.read_text())
        a, b = module.function(projected, "agx_launch_grid")
        grid = projected[a:b]
        guard = grid.index("if (unlikely(!ctx->stage[MESA_SHADER_COMPUTE].shader)) {\n"
                           "      AgxWin32AsahiMarkContextFault(ctx, 45u);\n      return;\n   }")
        self.assertLess(guard, grid.index("agx_get_compute_batch(ctx)"))
        self.assertLess(guard, grid.index("uncompiled->variants"))
        a, b = module.function(projected, "agx_get_passthrough_gs")
        get = projected[a:b]
        self.assertLess(get.index("   if (!cso)\n      return NULL;"),
                        get.index("cso->is_xfb_passthrough"))
        a, b = module.function(projected, "agx_apply_passthrough_gs")
        apply = projected[a:b]
        refused = apply.index("   if (!gs) {\n      AgxWin32AsahiMarkContextFault(ctx, 46u);\n"
                              "      return;\n   }")
        self.assertLess(refused, apply.index("ctx->base.bind_gs_state(&ctx->base, gs)"))
        self.assertLess(refused, apply.index("ctx->base.draw_vbo("))


if __name__ == "__main__":
    unittest.main()
