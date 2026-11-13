"""C6 step 3: the production VidPN DDIs over N targets, against a multi-path
fake VidPN manager (an extension of the rc106 fake to several paths).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The run-time display count stays 1 until a second broker instance exists,
so nothing on the bench exercises the N-path code.  This runs the real
IsSupportedVidPn, EnumVidPnCofuncModality and CommitVidPn walks with an
adapter of N = 2, 3 and 4 displays (AdmissionDisplayInitialize with N; the
host never wires that count into the driver run-time): extend and every
single-display topology (source s on any target t, e.g. "second screen only"
= source 0 on target 1) are supported, a clone, two sources on one target,
ids beyond N and more sources than connected targets are refused, a commit
moves the source's binding to its path's target, and every VidPN object the
DDIs acquire is released.  Mode answers come from the per-display provider
(the fixed panel for every display here).
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

import test_rc106_vidpn_scaled_modes as rc106

MANAGER = r'''
/* ---- fake N-path VidPN manager ---- */
#define MAX_MODES 64
#define MAX_PATHS 4
struct FakeSourceSet {
  D3DKMDT_VIDPN_SOURCE_MODE modes[MAX_MODES];
  unsigned count; int pinned; unsigned next_id;
};
struct FakeTargetSet {
  D3DKMDT_VIDPN_TARGET_MODE modes[MAX_MODES]; unsigned count; int pinned;
};
struct FakeMonitorSet { int unused; };
struct FakeVidPn {
  D3DKMDT_VIDPN_PRESENT_PATH path[MAX_PATHS];
  unsigned paths;
  struct FakeSourceSet *source[MAX_PATHS]; struct FakeTargetSet *target[MAX_PATHS];
  int acquired;
  int assigned_source[MAX_PATHS], assigned_target[MAX_PATHS], path_updates;
};
static struct FakeVidPn *current;

static NTSTATUS t_num(D3DKMDT_HVIDPNTOPOLOGY t, UINT s, SIZE_T *n) {
  unsigned i; *n = 0;
  for (i = 0; i < t->paths; ++i) *n += t->path[i].VidPnSourceId == s;
  return *n == 0 ? STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY : STATUS_SUCCESS;
}
static NTSTATUS t_first(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH **p) {
  if (t->paths == 0u) { *p = NULL; return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET; }
  *p = &t->path[0]; t->acquired++; return STATUS_SUCCESS;
}
static NTSTATUS t_next(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH *c,
                       const D3DKMDT_VIDPN_PRESENT_PATH **p) {
  unsigned i = (unsigned)(c - &t->path[0]);
  *p = NULL;
  assert(i < t->paths);
  if (i + 1u < t->paths) { *p = &t->path[i + 1u]; t->acquired++; return STATUS_SUCCESS; }
  return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
}
static NTSTATUS t_update(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH *p) {
  unsigned i;
  for (i = 0; i < t->paths; ++i)
    if (t->path[i].VidPnSourceId == p->VidPnSourceId &&
        t->path[i].VidPnTargetId == p->VidPnTargetId) {
      t->path[i].ContentTransformation.ScalingSupport = p->ContentTransformation.ScalingSupport;
      t->path[i].ContentTransformation.RotationSupport = p->ContentTransformation.RotationSupport;
    }
  t->path_updates++; return STATUS_SUCCESS;
}
static NTSTATUS t_release(D3DKMDT_HVIDPNTOPOLOGY t, const D3DKMDT_VIDPN_PRESENT_PATH *p) {
  (void)p; t->acquired--; return STATUS_SUCCESS;
}
static const DXGK_VIDPNTOPOLOGY_INTERFACE topology_if = {
  t_num, t_first, t_next, t_update, t_release };

static NTSTATUS s_pinned(D3DKMDT_HVIDPNSOURCEMODESET s, const D3DKMDT_VIDPN_SOURCE_MODE **m) {
  if (s->pinned < 0) { *m = NULL; return STATUS_GRAPHICS_MODE_NOT_PINNED; }
  *m = &s->modes[s->pinned]; current->acquired++; return STATUS_SUCCESS;
}
static NTSTATUS s_new(D3DKMDT_HVIDPNSOURCEMODESET s, D3DKMDT_VIDPN_SOURCE_MODE **m) {
  D3DKMDT_VIDPN_SOURCE_MODE *mode = malloc(sizeof(*mode));
  memset(mode, 0xa5, sizeof(*mode));
  mode->Id = ++s->next_id; *m = mode; current->acquired++;
  return STATUS_SUCCESS;
}
static NTSTATUS s_add(D3DKMDT_HVIDPNSOURCEMODESET s, const D3DKMDT_VIDPN_SOURCE_MODE *m) {
  assert(s->count < MAX_MODES);
  s->modes[s->count++] = *m; free((void *)m); current->acquired--;
  return STATUS_SUCCESS;
}
static NTSTATUS s_release(D3DKMDT_HVIDPNSOURCEMODESET s, const D3DKMDT_VIDPN_SOURCE_MODE *m) {
  if (m < &s->modes[0] || m >= &s->modes[MAX_MODES]) free((void *)m);
  current->acquired--; return STATUS_SUCCESS;
}
static const DXGK_VIDPNSOURCEMODESET_INTERFACE source_if = {
  s_pinned, s_new, s_add, s_release };
static NTSTATUS g_pinned(D3DKMDT_HVIDPNTARGETMODESET s, const D3DKMDT_VIDPN_TARGET_MODE **m) {
  if (s->pinned < 0) { *m = NULL; return STATUS_GRAPHICS_MODE_NOT_PINNED; }
  *m = &s->modes[s->pinned]; current->acquired++; return STATUS_SUCCESS;
}
static NTSTATUS g_new(D3DKMDT_HVIDPNTARGETMODESET s, D3DKMDT_VIDPN_TARGET_MODE **m) {
  D3DKMDT_VIDPN_TARGET_MODE *mode = calloc(1, sizeof(*mode));
  mode->Id = 100u + s->count; *m = mode; current->acquired++;
  return STATUS_SUCCESS;
}
static NTSTATUS g_add(D3DKMDT_HVIDPNTARGETMODESET s, const D3DKMDT_VIDPN_TARGET_MODE *m) {
  s->modes[s->count++] = *m; free((void *)m); current->acquired--;
  return STATUS_SUCCESS;
}
static NTSTATUS g_release(D3DKMDT_HVIDPNTARGETMODESET s, const D3DKMDT_VIDPN_TARGET_MODE *m) {
  if (m < &s->modes[0] || m >= &s->modes[MAX_MODES]) free((void *)m);
  current->acquired--; return STATUS_SUCCESS;
}
static const DXGK_VIDPNTARGETMODESET_INTERFACE target_if = {
  g_pinned, g_new, g_add, g_release };

static NTSTATUS v_topology(D3DKMDT_HVIDPN v, D3DKMDT_HVIDPNTOPOLOGY *t,
                           const DXGK_VIDPNTOPOLOGY_INTERFACE **i) {
  *t = v; *i = &topology_if; return STATUS_SUCCESS;
}
/* Mode sets exist per source / target id (ids below MAX_PATHS). */
static NTSTATUS v_acq_source(D3DKMDT_HVIDPN v, UINT id, D3DKMDT_HVIDPNSOURCEMODESET *s,
                             const DXGK_VIDPNSOURCEMODESET_INTERFACE **i) {
  assert(id < MAX_PATHS); *s = v->source[id]; *i = &source_if; v->acquired++;
  return STATUS_SUCCESS;
}
static NTSTATUS v_rel_source(D3DKMDT_HVIDPN v, D3DKMDT_HVIDPNSOURCEMODESET s) {
  unsigned i, owned = 0;
  for (i = 0; i < MAX_PATHS; ++i) owned |= s == v->source[i];
  if (!owned) free(s);
  v->acquired--; return STATUS_SUCCESS;
}
static NTSTATUS v_new_source(D3DKMDT_HVIDPN v, UINT id, D3DKMDT_HVIDPNSOURCEMODESET *s,
                             const DXGK_VIDPNSOURCEMODESET_INTERFACE **i) {
  struct FakeSourceSet *set = calloc(1, sizeof(*set));
  assert(id < MAX_PATHS); set->pinned = -1; set->next_id = 1000u;
  *s = set; *i = &source_if; v->acquired++; return STATUS_SUCCESS;
}
static NTSTATUS v_assign_source(D3DKMDT_HVIDPN v, UINT id, D3DKMDT_HVIDPNSOURCEMODESET s) {
  assert(id < MAX_PATHS);
  if (v->source[id] != s) free(v->source[id]);
  v->source[id] = s; v->assigned_source[id]++; v->acquired--; return STATUS_SUCCESS;
}
static NTSTATUS v_acq_target(D3DKMDT_HVIDPN v, UINT id, D3DKMDT_HVIDPNTARGETMODESET *s,
                             const DXGK_VIDPNTARGETMODESET_INTERFACE **i) {
  assert(id < MAX_PATHS); *s = v->target[id]; *i = &target_if; v->acquired++;
  return STATUS_SUCCESS;
}
static NTSTATUS v_rel_target(D3DKMDT_HVIDPN v, D3DKMDT_HVIDPNTARGETMODESET s) {
  unsigned i, owned = 0;
  for (i = 0; i < MAX_PATHS; ++i) owned |= s == v->target[i];
  if (!owned) free(s);
  v->acquired--; return STATUS_SUCCESS;
}
static NTSTATUS v_new_target(D3DKMDT_HVIDPN v, UINT id, D3DKMDT_HVIDPNTARGETMODESET *s,
                             const DXGK_VIDPNTARGETMODESET_INTERFACE **i) {
  struct FakeTargetSet *set = calloc(1, sizeof(*set));
  assert(id < MAX_PATHS); set->pinned = -1; *s = set; *i = &target_if; v->acquired++;
  return STATUS_SUCCESS;
}
static NTSTATUS v_assign_target(D3DKMDT_HVIDPN v, UINT id, D3DKMDT_HVIDPNTARGETMODESET s) {
  assert(id < MAX_PATHS);
  if (v->target[id] != s) free(v->target[id]);
  v->target[id] = s; v->assigned_target[id]++; v->acquired--; return STATUS_SUCCESS;
}
static const DXGK_VIDPN_INTERFACE vidpn_if = {
  v_topology, v_acq_source, v_rel_source, v_new_source, v_assign_source,
  v_acq_target, v_rel_target, v_new_target, v_assign_target };
static NTSTATUS query_vidpn(D3DKMDT_HVIDPN v, UINT version,
                            const DXGK_VIDPN_INTERFACE **i) {
  assert(version == DXGK_VIDPN_INTERFACE_VERSION_V1);
  current = v; *i = &vidpn_if; return STATUS_SUCCESS;
}

static ADMISSION_SCANOUT_RUNTIME runtime;
static ADMISSION_CONTEXT context;

/* An adapter of n displays, every one a fixed panel; the scan-out of the
 * broker page (display 0) is started at the native mode. */
static void start(unsigned n, unsigned connected) {
  APPLE_AGX_SCANOUT_IO io;
  unsigned i;
  memset(&broker, 0, sizeof(broker));
  memset(&runtime, 0, sizeof(runtime));
  memset(&context, 0, sizeof(context));
  broker.caps = APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES;
  memset(&io, 0, sizeof(io));
  io.NowMs = now_ms; io.Read32 = rd32; io.Read64 = rd64;
  io.Write32 = wr32; io.Write64 = wr64;
  assert(AppleAgxFixedPanelInitialize(&runtime.Panel, &io, 0x80000000ULL,
                                      0x3b800000ULL, 1ULL, 4u) == AppleAgxFixedPanelOk);
  assert(AppleAgxFixedPanelStart(&runtime.Panel, 100ULL) == AppleAgxFixedPanelOk);
  runtime.Adapter = &context;
  AdmissionDisplayInitialize(&context, n);
  assert(AdmissionDisplayCount(&context) == n);
  context.Binding.ConnectedMask = connected;
  context.Display[0].ScanoutRuntime = &runtime;
  context.Started = TRUE;
  context.Interface.DxgkCbQueryVidPnInterface = query_vidpn;
  for (i = 0; i < n; ++i) {
    assert(context.Display[i].Modes == &AdmissionFixedPanelModeProvider);
    context.Display[i].DisplayActive = TRUE;
    context.Display[i].SourceVisible = TRUE;
    context.Display[i].CommittedWidth = 2560u; context.Display[i].CommittedHeight = 1600u;
    context.Display[i].CommittedStride = 10240u;
    context.Display[i].CommittedFormat = D3DDDIFMT_A8R8G8B8;
    context.Display[i].CommittedScaling = D3DKMDT_VPPS_IDENTITY;
  }
  assert(AdmissionScanoutCommit(&context, 2560u, 1600u, 10240u, D3DDDIFMT_A8R8G8B8,
                                D3DKMDT_VPPS_IDENTITY) == STATUS_SUCCESS);
}

/* A VidPN with the given (source, target) paths; source modes pinned at the
 * native mode when pin != 0. */
static struct FakeVidPn *vidpn(unsigned count, const unsigned (*pairs)[2], int pin) {
  struct FakeVidPn *v = calloc(1, sizeof(*v));
  unsigned i;
  v->paths = count;
  for (i = 0; i < MAX_PATHS; ++i) {
    v->source[i] = calloc(1, sizeof(*v->source[i]));
    v->source[i]->pinned = -1; v->source[i]->next_id = 1u + 100u * i;
    v->target[i] = calloc(1, sizeof(*v->target[i]));
    v->target[i]->pinned = -1;
  }
  for (i = 0; i < count; ++i) {
    v->path[i].VidPnSourceId = pairs[i][0];
    v->path[i].VidPnTargetId = pairs[i][1];
    v->path[i].ContentTransformation.Scaling = pin ? D3DKMDT_VPPS_IDENTITY : D3DKMDT_VPPS_UNPINNED;
    v->path[i].ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
    v->path[i].GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    if (pin && pairs[i][0] < MAX_PATHS) {
      struct FakeSourceSet *s = v->source[pairs[i][0]];
      D3DKMDT_VIDPN_SOURCE_MODE *m = &s->modes[s->count];
      memset(m, 0, sizeof(*m));
      m->Id = 77u; m->Type = D3DKMDT_RMT_GRAPHICS;
      m->Format.Graphics.PrimSurfSize.cx = 2560u; m->Format.Graphics.PrimSurfSize.cy = 1600u;
      m->Format.Graphics.VisibleRegionSize = m->Format.Graphics.PrimSurfSize;
      m->Format.Graphics.Stride = 10240u; m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
      m->Format.Graphics.ColorBasis = D3DKMDT_CB_SCRGB;
      m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
      s->pinned = (int)s->count++;
    }
  }
  return v;
}
static void done(struct FakeVidPn *v) {
  unsigned i;
  assert(v->acquired == 0);
  for (i = 0; i < MAX_PATHS; ++i) { free(v->source[i]); free(v->target[i]); }
  free(v);
}
static BOOLEAN supported(struct FakeVidPn *v) {
  DXGKARG_ISSUPPORTEDVIDPN args;
  args.hDesiredVidPn = v; args.IsVidPnSupported = 0xa5;
  assert(AdmissionIsSupportedVidPnImpl(&context, &args) == STATUS_SUCCESS);
  return args.IsVidPnSupported;
}
static NTSTATUS enum_cofunc(struct FakeVidPn *v) {
  DXGKARG_ENUMVIDPNCOFUNCMODALITY args;
  memset(&args, 0, sizeof(args));
  args.hConstrainingVidPn = v; args.EnumPivotType = D3DKMDT_EPT_NOPIVOT;
  return AdmissionDdiEnumVidPnCofuncModality(&context, &args);
}
static NTSTATUS commit(struct FakeVidPn *v, UINT source) {
  DXGKARG_COMMITVIDPN args;
  memset(&args, 0, sizeof(args));
  args.hFunctionalVidPn = v; args.AffectedVidPnSourceId = source;
  return AdmissionDdiCommitVidPn(&context, &args);
}

static void test_n_targets(unsigned n) {
  unsigned pairs[MAX_PATHS][2], s, t, k;
  struct FakeVidPn *v;
  const unsigned all = (1u << n) - 1u;

  /* Extend: every source on its own target, at every pin state. */
  for (s = 0; s < n; ++s) { pairs[s][0] = s; pairs[s][1] = s; }
  start(n, all);
  v = vidpn(n, (const unsigned (*)[2])pairs, 1); assert(supported(v)); done(v);
  v = vidpn(n, (const unsigned (*)[2])pairs, 0);
  assert(enum_cofunc(v) == STATUS_SUCCESS);
  for (s = 0; s < n; ++s) {
    /* every path got its own source and target mode sets */
    assert(v->assigned_source[s] == 1 && v->assigned_target[s] == 1);
    assert(v->source[s]->count == 1u && v->target[s]->count == 1u);
    assert(v->path[s].ContentTransformation.ScalingSupport.Identity);
  }
  assert(v->path_updates == (int)n);
  done(v);

  /* Any single display only: source s alone on target t; committing it moves
   * source s to target t ("second screen only" is s = 0, t = 1). */
  for (s = 0; s < n; ++s)
    for (t = 0; t < n; ++t) {
      start(n, all);
      pairs[0][0] = s; pairs[0][1] = t;
      v = vidpn(1u, (const unsigned (*)[2])pairs, 1);
      assert(supported(v));
      assert(commit(v, s) == STATUS_SUCCESS);
      assert(AdmissionDisplayForSource(&context, s) == &context.Display[t]);
      assert(context.Display[t].DisplayActive && context.Display[t].CommittedWidth == 2560u);
      for (k = 0; k < n; ++k)
        if (k != s && k == t)
          assert(AdmissionDisplayForSource(&context, k) == NULL);
      done(v);
      v = vidpn(1u, (const unsigned (*)[2])pairs, 0);
      assert(enum_cofunc(v) == STATUS_SUCCESS);
      assert(v->assigned_source[s] == 1 && v->assigned_target[t] == 1);
      done(v);
    }

  /* Clone refused: one source on two targets. */
  start(n, all);
  pairs[0][0] = 0; pairs[0][1] = 0; pairs[1][0] = 0; pairs[1][1] = n - 1u;
  v = vidpn(2u, (const unsigned (*)[2])pairs, 1); assert(!supported(v)); done(v);
  v = vidpn(2u, (const unsigned (*)[2])pairs, 0);
  assert(enum_cofunc(v) == STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED); done(v);

  /* Two sources on one target refused. */
  pairs[0][0] = 0; pairs[0][1] = 1; pairs[1][0] = 1; pairs[1][1] = 1;
  v = vidpn(2u, (const unsigned (*)[2])pairs, 1); assert(!supported(v)); done(v);

  /* Ids beyond the display count. */
  pairs[0][0] = n; pairs[0][1] = 0;
  v = vidpn(1u, (const unsigned (*)[2])pairs, 1); assert(!supported(v)); done(v);
  pairs[0][0] = 0; pairs[0][1] = n;
  v = vidpn(1u, (const unsigned (*)[2])pairs, 1); assert(!supported(v)); done(v);
  v = vidpn(1u, (const unsigned (*)[2])pairs, 1);
  assert(commit(v, 0u) == STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED); done(v);

  /* More sources than connected targets: with k targets connected, k paths
   * are supported and k + 1 are not. */
  for (k = 1; k < n; ++k) {
    start(n, (1u << k) - 1u);
    for (s = 0; s <= k; ++s) { pairs[s][0] = s; pairs[s][1] = s; }
    v = vidpn(k, (const unsigned (*)[2])pairs, 1); assert(supported(v)); done(v);
    v = vidpn(k + 1u, (const unsigned (*)[2])pairs, 1); assert(!supported(v)); done(v);
    v = vidpn(k + 1u, (const unsigned (*)[2])pairs, 0);
    assert(enum_cofunc(v) == STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED); done(v);
  }
  printf("N=%u targets PASS\n", n);
}

int main(int argc, char **argv) {
  int i;
  for (i = 1; i < argc; ++i) test_n_targets((unsigned)atoi(argv[i]));
  return 0;
}
'''


class C6VidPnNTargets(unittest.TestCase):
    def test_vidpn_ddis_with_n_targets(self):
        display = (rc106.KMD / "src" / "display.c").read_text()
        scanout = (rc106.KMD / "src" / "scanout_windows.c").read_text()
        panel = (rc106.KMD / "src" / "display_fixed_panel.c").read_text()
        header = (rc106.KMD / "include" / "render_admission.h").read_text()
        body = "\n".join(rc106.extract(scanout, name) for name in rc106.SCANOUT_FUNCTIONS)
        body += "\n" + "\n".join(rc106.extract(panel, name) for name in rc106.PROVIDER_FUNCTIONS)
        body += "\n" + panel[panel.index(
            "const ADMISSION_DISPLAY_MODE_PROVIDER AdmissionFixedPanelModeProvider"):]
        body += "\n" + re.search(r"typedef struct _ADMISSION_ENUM_PATH_RECEIPT \{.*?\} "
                                 r"ADMISSION_ENUM_PATH_RECEIPT;", display, re.S).group(0)
        body += "\n" + "\n".join(rc106.extract(display, name) for name in rc106.DISPLAY_FUNCTIONS
                                 if name != "AdmissionDdiRecommendMonitorModes")
        receipt = re.search(r"typedef struct _ADMISSION_DISPLAY_MODES_RECEIPT \{.*?\} "
                            r"ADMISSION_DISPLAY_MODES_RECEIPT;", header, re.S).group(0)
        provider = re.search(r"struct _ADMISSION_CONTEXT;\ntypedef struct _ADMISSION_DISPLAY_MODE \{.*?\} "
                             r"ADMISSION_DISPLAY_MODE_PROVIDER;", header, re.S).group(0)
        broker = rc106.FAKE[:rc106.FAKE.index("/* ---- fake VidPN manager ---- */")]
        shim = rc106.SHIM.replace("RECEIPT_STRUCT", receipt).replace("PROVIDER_TYPES", provider)
        with tempfile.TemporaryDirectory() as tmp:
            program = Path(tmp) / "vidpn_n.c"
            program.write_text(shim + body + broker + MANAGER)
            binary = Path(tmp) / "vidpn_n"
            subprocess.run(
                [os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-Wno-unused-function", "-ftrivial-auto-var-init=pattern",
                 "-fsanitize=address,undefined", "-I", str(rc106.SHARED / "include"),
                 "-I", str(rc106.KMD / "include"), str(program),
                 str(rc106.SHARED / "src" / "apple_agx_fixed_panel.c"),
                 str(rc106.SHARED / "src" / "apple_agx_scanout.c"),
                 str(rc106.KMD / "src" / "display_topology.c"), "-o", str(binary)],
                check=True)
            run = subprocess.run([str(binary), "2", "3", "4"], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            for n in (2, 3, 4):
                self.assertIn("N=%d targets PASS" % n, run.stdout)


if __name__ == "__main__":
    unittest.main()
