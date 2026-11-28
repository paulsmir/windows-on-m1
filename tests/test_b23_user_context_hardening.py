"""B23: user-context isolation hardening (GPU-USER-CONTEXT-MAPPINGS-AUDIT).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- D1a: under G3 a user (non-system, non-GDI) context created without
  VirtualAddressing gets a patch-list context whose streams are not tied to
  the process graph.
- U1: a compute, prelude, present or template job whose BeginJob leased no
  VM slot (JobVmSlot 0) is built for slot 1 anyway, where another process's
  translation or no translation may be live.
- D1b: a UMD-written compute stream (mixed batch) scheduled in VM slot 63,
  the legacy KMD context that maps the local reserve and backend arena.
- D1c: context 63 mapping the whole local reserve (every process's local
  memory, the private pool, the backend arena with the firmware queue
  objects) and backend-arena shader aliases GPU-writable under G3, where no
  job runs in it.
- U2: a render job whose firmware-visible command copies name another VM
  slot than its lease (the shared template arena is retargeted per job).
- D2: GPU-private cached leaves published while unmap performs no GPU cache
  invalidation before page reuse (stale lines across processes).
- C10: a v1/v2 render envelope admitted on the G3 path, where v2 lets the
  UMD hand the firmware buffer manager page and block lists it built.
- U4: KMD-owned tiler list words corrupted by a user shader carried into
  the next scene, or a restore that runs while a scene is in flight or
  rewrites words the KMD does not own.
- U4 measurement: a list observation that writes the lists, misses scenes,
  or ships in a production build.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / 'drivers/apple-agx/shared'
RENDER = ROOT / 'drivers/apple-agx/render-admission'
CC = os.environ.get('CC', 'clang')
STRICT = ['-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined']


def function(source, name):
    match = re.search(r'(?m)^(?:static\s+)?[A-Za-z_][\w \t\*]*\b' + re.escape(name) +
                      r'\s*\([^;{]*\)\s*\{', source)
    if match is None:
        raise AssertionError('missing function ' + name)
    depth, pos = 1, match.end()
    while depth:
        depth += {'{': 1, '}': -1}.get(source[pos], 0)
        pos += 1
    return source[match.start():pos]


def g3_only(source):
    """The source as the G3 build sees it: the '#else' branch of every
    '#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)' and the '#if' branch of
    every '#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)' removed."""
    out, pos = [], 0
    positive = '#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)\n'
    negative = '#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)\n'
    while True:
        hits = [(source.find(o, pos), o) for o in (positive, negative)]
        hits = [h for h in hits if h[0] >= 0]
        if not hits:
            out.append(source[pos:])
            return ''.join(out)
        start, opener = min(hits)
        depth, i, else_at = 1, start + len(opener), None
        while True:
            line_end = source.index('\n', i)
            line = source[i:line_end].strip()
            if line.startswith('#if'):
                depth += 1
            elif line.startswith('#endif'):
                depth -= 1
                if depth == 0:
                    break
            elif line.startswith('#else') and depth == 1:
                else_at = i
            i = line_end + 1
        if opener == positive:
            out.append(source[pos:else_at if else_at is not None else i])
            pos = i
        else:
            out.append(source[pos:start])
            pos = else_at if else_at is not None else i


def compile_run(test, case, sources, defines=(), includes=()):
    with tempfile.TemporaryDirectory(prefix='b23-') as tmp:
        d = Path(tmp)
        (d / 'case.c').write_text(case)
        cmd = [CC, *STRICT, *('-D' + x for x in defines),
               *('-I' + str(x) for x in includes),
               str(d / 'case.c'), *(str(s) for s in sources), '-o', str(d / 'case')]
        built = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        test.assertEqual(built.returncode, 0, built.stdout + built.stderr)
        ran = subprocess.run([str(d / 'case')], capture_output=True, text=True, timeout=60)
        test.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


class G3ContextAdmission(unittest.TestCase):
    """D1a: G3 admits a context without VirtualAddressing only for the
    system (paging) and GDI contexts dxgkrnl itself creates."""

    def test_non_va_user_context_is_refused(self):
        compile_run(self, r'''
#include <assert.h>
#include "render_objects.h"
int main(void) {
  assert(AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_VIRTUAL_ADDRESSING));
  assert(AdmissionObjectsG3ContextAllowed(
      ADMISSION_CONTEXT_VIRTUAL_ADDRESSING | ADMISSION_CONTEXT_TEST));
  assert(AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_SYSTEM));
  assert(AdmissionObjectsG3ContextAllowed(
      ADMISSION_CONTEXT_SYSTEM | ADMISSION_CONTEXT_VIRTUAL_ADDRESSING));
  assert(AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_GDI));
  /* A user context without VirtualAddressing (LegacyMode/patch list). */
  assert(!AdmissionObjectsG3ContextAllowed(0u));
  assert(!AdmissionObjectsG3ContextAllowed(ADMISSION_CONTEXT_TEST));
  return 0;
}
''', [RENDER / 'src/objects.c'], defines=['APPLE_AGX_GPUVA_G3_QUALIFICATION'],
            includes=[RENDER / 'include'])

    def test_create_context_applies_the_rule_before_any_object(self):
        callback = function((RENDER / 'src/callbacks.c').read_text(),
                            'AdmissionDdiCreateContext')
        rule = callback.index('AdmissionObjectsG3ContextAllowed(flags)')
        self.assertLess(callback.index('ADMISSION_CONTEXT_VALID_FLAGS'), rule)
        self.assertLess(rule, callback.index('ExAllocatePool2('))
        guard = callback[:rule]
        self.assertGreater(guard.rindex('#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)'),
                           guard.rindex('#endif'))


class G3JobSlot(unittest.TestCase):
    """U1: every G3 builder takes the slot BeginJob leased; with no lease
    the build fails (receipt: BuildStep NO_JOB_SLOT and a refusal count)."""

    def test_job_slot_requires_a_lease(self):
        helper = function((RENDER / 'src/render_backend_image.c').read_text(),
                          'AdmissionBackendImageJobSlot')
        compile_run(self, r'''
#include <assert.h>
typedef unsigned int APPLE_AGX_U32; typedef unsigned char APPLE_AGX_BOOL;
#define APPLE_AGX_TRUE 1
#define APPLE_AGX_FALSE 0
#define ADMISSION_BACKEND_IMAGE_NULL ((void *)0)
#define ADMISSION_BACKEND_IMAGE_MAX_JOB_SLOT 62u
typedef struct { APPLE_AGX_BOOL Ready; APPLE_AGX_U32 BoundFence, JobVmSlot; } ADMISSION_BACKEND_IMAGE;
''' + helper + r'''
int main(void) {
  ADMISSION_BACKEND_IMAGE i = {APPLE_AGX_TRUE, 7u, 0u};
  APPLE_AGX_U32 slot = 99u;
  /* No lease: refused, and the output names no slot. */
  assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 0u);
  i.JobVmSlot = 1u; assert(AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 1u);
  i.JobVmSlot = 4u; assert(AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 4u);
  /* Another fence's slot, the legacy context 63, out-of-range values. */
  assert(!AdmissionBackendImageJobSlot(&i, 8u, &slot) && slot == 0u);
  assert(!AdmissionBackendImageJobSlot(&i, 0u, &slot));
  i.JobVmSlot = 63u; assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot));
  i.JobVmSlot = 64u; assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot));
  i.JobVmSlot = 62u; assert(AdmissionBackendImageJobSlot(&i, 7u, &slot) && slot == 62u);
  i.Ready = APPLE_AGX_FALSE; assert(!AdmissionBackendImageJobSlot(&i, 7u, &slot));
  assert(!AdmissionBackendImageJobSlot((void *)0, 7u, &slot));
  i.Ready = APPLE_AGX_TRUE; assert(!AdmissionBackendImageJobSlot(&i, 7u, (void *)0));
  return 0;
}
''', [])

    def test_builders_have_no_slot_one_fallback(self):
        text = (RENDER / 'src/backend_platform_windows.c').read_text()
        g3 = g3_only(text)
        self.assertNotRegex(g3, r'JobVmSlot\s*\?\s*\S*JobVmSlot\s*:')
        self.assertNotIn('VmSlot = ADMISSION_GPUVA_G3_JOB_VM_SLOT', g3)
        compute = function(text, 'AdmissionExternalBuildComputeJob')
        self.assertIn('AdmissionJobSlotWindows(runtime, fence, &input.VmSlot)', compute)
        build = function(text, 'AdmissionExternalBuildJob')
        self.assertGreaterEqual(build.count('AdmissionJobSlotWindows(runtime,'), 2)
        self.assertLess(build.index('AdmissionJobSlotWindows(runtime,'),
                        build.index('AdmissionBackendImageRetargetVmSlot('))
        slot = function(text, 'AdmissionJobSlotWindows')
        self.assertIn('ADMISSION_KICK_BUILD_NO_JOB_SLOT', slot)
        self.assertIn('G3JobSlotRefusals', slot)
        prepare = function(text, 'AdmissionPrepareUnmanagedInitBm')
        self.assertNotIn('ADMISSION_GPUVA_G3_JOB_VM_SLOT', prepare)

    def test_begin_job_always_publishes_the_lease(self):
        begin = function((RENDER / 'src/gpuva_g3_windows.c').read_text(),
                         'AdmissionGpuvaG3BeginJobAs')
        self.assertIn('adapter->BackendImage.JobVmSlot = process->Graph.Slot;', begin)
        self.assertNotIn('if (process->Graph.SlotTable)\n'
                         '      adapter->BackendImage.JobVmSlot', begin)


class G3NoUserStreamInContext63(unittest.TestCase):
    """D1b: no G3 builder schedules a stream in the legacy KMD context 63;
    the mixed-batch compute stream (written by the UMD) runs in the leased
    process slot or is refused."""

    def test_mixed_batch_compute_takes_the_leased_slot(self):
        text = g3_only((RENDER / 'src/backend_platform_windows.c').read_text())
        build = function(text, 'AdmissionExternalBuildJob')
        mixed = build[build.index('APPLE_AGX_WIN32_COMMAND_VERSION_MIXED_BATCH'):]
        mixed = mixed[:mixed.index('AppleAgxRenderSharedMemoryBuildCompute(')]
        self.assertNotIn('ADMISSION_MEMORY_UAT_CONTEXT', mixed)
        self.assertIn('AdmissionJobSlotWindows(runtime,Submission->Submission.Fence,'
                      '&input.VmSlot)', mixed)
        self.assertNotRegex(text, r'VmSlot\s*=\s*ADMISSION_MEMORY_UAT_CONTEXT')


class G3Context63Window(unittest.TestCase):
    """D1c: under G3 the legacy context 63 maps no part of the local reserve
    (VidMm segment 2 of every process, the private pool, the backend arena
    with the firmware queue objects) and no backend-arena shader alias; its
    TTBR pair stays published and the CPU-side VA assignment (0x1500000000,
    the backend arena GPU address the template relocations use) is kept.
    Non-G3 builds, whose template jobs run in context 63, keep the full
    window. The window behaviour itself: test_apple_agx_residency."""

    def test_memory_runtime_maps_no_local_window_under_g3(self):
        text = (RENDER / 'src/memory_runtime_windows.c').read_text()
        start = function(text, 'AdmissionMemoryRuntimeStart')
        self.assertIn('AppleAgxResidencyMap64KWindow(', start)
        self.assertNotIn('AppleAgxResidencyMap64K(', start)
        self.assertRegex(text, r'#if defined\(APPLE_AGX_GPUVA_G3_QUALIFICATION\)\n'
                               r'#define ADMISSION_CONTEXT63_WINDOW_BYTES\(Length\) 0ULL\n'
                               r'#else\n'
                               r'#define ADMISSION_CONTEXT63_WINDOW_BYTES\(Length\) \(Length\)\n'
                               r'#endif')
        destroy = function(text, 'AdmissionMemoryRuntimeDestroy')
        self.assertIn('AppleAgxResidencyUnmap64KWindow(', destroy)
        self.assertIn('Runtime->LocalWindowBytes', destroy)
        g3 = g3_only(start)
        self.assertNotIn('AppleAgxUatGpuPipelineShared', g3)
        self.assertNotIn('AdmissionDynamicOverlayShaderAliases', g3)
        self.assertIn('AppleAgxUatPublishJ313Context(', g3)


class TemplateSlotPerJobCopies(unittest.TestCase):
    """U2: the template arena is a CPU-side template. Each render build
    copies its command objects 15..19 (Start/Finalize 3D and TA, the 3D/TA
    work commands, InitBM only with InitBM) into the job's own render-slot
    copies, which the firmware reads (bind_relocation_objects); the window
    never reuses a render slot while its job is in flight. The arena's
    context_id fields are rewritten before a build, so a running job's
    commands do not change. The build now refuses a job whose own copies do
    not all name its leased slot (a stale or concurrently retargeted arena
    fails closed instead of running in another slot)."""

    def test_copied_context_ids_must_name_the_job_slot(self):
        compile_run(self, r'''
#include <assert.h>
#include <stdlib.h>
#include "apple_agx_render_template.h"
#include "apple_agx_render_template_vm_slot.h"
static const struct { unsigned o, off; } F[] = {
  {16u, 0x004u}, {18u, 0x00cu}, {19u, 0x00cu}, {15u, 0x04cu},
  {15u, 0x284u}, {17u, 0x034u}, {17u, 0x22cu}};
int main(void) {
  const APPLE_AGX_RENDER_TEMPLATE_OBJECT_LAYOUT *l = AppleAgxRenderTemplateObjectLayouts();
  APPLE_AGX_EXP208_RELOCATION_OBJECT o[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT] = {{0}};
  unsigned i;
  for (i = 15u; i <= 19u; ++i) {
    o[i].Size = l[i].Size; o[i].Data = calloc(1, l[i].Size); assert(o[i].Data);
  }
  for (i = 0u; i < 7u; ++i) o[F[i].o].Data[F[i].off] = 4u;
  assert(AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_TRUE));
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 3u, APPLE_AGX_FALSE));
  /* One TA Finalize copy still naming another slot. */
  o[17].Data[0x22c] = 2u;
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_FALSE));
  o[17].Data[0x22c] = 4u;
  o[17].Data[0x22d] = 1u; /* upper bytes of the 32-bit field */
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_FALSE));
  o[17].Data[0x22d] = 0u;
  /* InitBM's copy belongs to this job only when the job includes InitBM. */
  o[16].Data[0x004] = 2u;
  assert(AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_FALSE));
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_TRUE));
  o[16].Data[0x004] = 4u;
  /* Slot range, missing copies, short copies, short arrays. */
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 0u, APPLE_AGX_TRUE));
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 63u, APPLE_AGX_TRUE));
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, 19u, 4u, APPLE_AGX_TRUE));
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs((void *)0, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_TRUE));
  o[15].Size = 0x284u;
  assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_TRUE));
  o[15].Size = l[15].Size;
  { unsigned char *d = o[18].Data; o[18].Data = (void *)0;
    assert(!AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_TRUE));
    o[18].Data = d; }
  assert(AppleAgxRenderTemplateCopiedVmSlotIs(o, APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, 4u, APPLE_AGX_TRUE));
  for (i = 15u; i <= 19u; ++i) free(o[i].Data);
  return 0;
}
''', [SHARED / 'src/apple_agx_render_template_vm_slot.c',
              SHARED / 'src/apple_agx_render_template.generated.c',
              SHARED / 'src/apple_agx_relocation.c'], includes=[SHARED / 'include'])

    def test_render_build_checks_the_copies_before_returning_the_job(self):
        text = g3_only((RENDER / 'src/backend_platform_windows.c').read_text())
        build = function(text, 'AdmissionExternalBuildJob')
        built = build.index('ADMISSION_KICK_BUILD_RENDER_BUILT;')
        check = build.index('AppleAgxRenderTemplateCopiedVmSlotIs(')
        self.assertLess(built, check)
        self.assertLess(build.index('AdmissionBackendImageRetargetVmSlot('), built)
        self.assertIn('Plan->IncludeInitBm', build[check:check + 300])


class PrivateCachedRefused(unittest.TestCase):
    """D2: GPU-private cached leaves are refused until unmap invalidates the
    GPU caches before a page is reused: a graph that asks for them (the
    Wom1GpuPrivateCached switch) still publishes coherent leaves."""

    def test_cached_switch_publishes_coherent_leaves(self):
        compile_run(self, r'''
#include "apple_agx_gpuva_g3_graph.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
struct fixture { AGX_GPUVA_V5_REQUEST request; AGX_GPUVA_V5_RESPONSE response;
  unsigned leaf_updates, cached_updates; };
static bool write64(void *o, unsigned off, unsigned long long v) {
  struct fixture *f = o;
  if (off < AGX_GPUVA_V5_OFFSET || off + 8u > AGX_GPUVA_V5_OFFSET + sizeof(f->request)) return false;
  memcpy((unsigned char *)&f->request + off - AGX_GPUVA_V5_OFFSET, &v, sizeof(v)); return true;
}
static bool write32(void *o, unsigned off, unsigned int v) {
  struct fixture *f = o;
  if (off != AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_DOORBELL || v != 1u) return false;
  if (f->request.Command == AGX_GPUVA_V5_UPDATE_LEAF) {
    ++f->leaf_updates;
    if (f->request.Flags & AGX_GPUVA_V5_LEAF_PRIVATE_CACHED) ++f->cached_updates;
  }
  memset(&f->response, 0, sizeof(f->response));
  f->response.Receipt = f->request.Sequence; f->response.Epoch = 7u;
  if (f->request.Command == AGX_GPUVA_V5_LEASE) f->response.Token = 0x77u;
  return true;
}
static bool read64(void *o, unsigned off, unsigned long long *v) {
  struct fixture *f = o;
  if (off < AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET ||
      off + 8u > AGX_GPUVA_V5_OFFSET + AGX_GPUVA_V5_RESPONSE_OFFSET + sizeof(f->response)) return false;
  memcpy(v, (const unsigned char *)&f->response + off - AGX_GPUVA_V5_OFFSET -
         AGX_GPUVA_V5_RESPONSE_OFFSET, sizeof(*v)); return true;
}
static void barrier(void *o) { (void)o; }
static void *allocate(void *o, unsigned long long b) { (void)o; return malloc((size_t)b); }
static void release(void *o, void *p) { (void)o; free(p); }
int main(void) {
  struct fixture f; APPLE_AGX_GPUVA_V5_CLIENT client; APPLE_AGX_GPUVA_G3_GRAPH g;
  APPLE_AGX_GPUVA_V5_IO io = {&f, write64, read64, write32, barrier, 0};
  bool unavailable = true;
  memset(&f, 0, sizeof(f));
  assert(AppleAgxGpuvaV5ClientInit(&client, &io));
  assert(AppleAgxGpuvaG3GraphInit(&g, &client, 1u, 1u, allocate, release, 0));
  assert(AppleAgxGpuvaG3GraphCreate(&g, 0x10000000ULL, false));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&g, 0x10004000ULL, 1u));
  assert(AppleAgxGpuvaG3GraphRegisterTable(&g, 0x10008000ULL, 2u));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&g, 0x10000000ULL, 0u, 0x10004000ULL));
  assert(AppleAgxGpuvaG3GraphUpdateParent(&g, 0x10004000ULL, 0u, 0x10008000ULL));
  g.PrivateCached = 1u; /* the switch as the KMD would set it */
  assert(AppleAgxGpuvaG3GraphTryLeafBackingEx(&g, 0x10008000ULL, 3u, 0x20000000ULL,
      true, AppleAgxGpuvaG3LocalBacking, &unavailable, true));
  assert(!unavailable && f.leaf_updates == 1u && f.cached_updates == 0u);
  /* Unmap, then reuse of the page for another mapping: still coherent. */
  assert(AppleAgxGpuvaG3GraphTryLeafBackingEx(&g, 0x10008000ULL, 3u, 0ULL,
      false, AppleAgxGpuvaG3LocalBacking, &unavailable, true));
  assert(AppleAgxGpuvaG3GraphTryLeafBackingEx(&g, 0x10008000ULL, 4u, 0x20000000ULL,
      true, AppleAgxGpuvaG3LocalBacking, &unavailable, true));
  assert(f.leaf_updates == 3u && f.cached_updates == 0u);
  assert(!AGX_GPUVA_V5_PRIVATE_CACHED_PERMITTED);
  return 0;
}
''', [SHARED / 'src/apple_agx_gpuva_g3_graph.c',
              SHARED / 'src/apple_agx_gpuva_broker_v5_client.c'],
            includes=[SHARED / 'include'])

    def test_kmd_never_enables_the_switch_while_refused(self):
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        start = function(g3, 'AdmissionGpuvaG3Start')
        self.assertRegex(start, r'requested != 0u && AGX_GPUVA_V5_PRIVATE_CACHED_PERMITTED &&')
        self.assertIn('AGX_GPUVA_V5_PRIVATE_CACHED_PERMITTED && adapter->GpuPrivateCached', g3)


class G3RenderEnvelopeVersions(unittest.TestCase):
    """T1.5 C10: on the G3 path a render envelope is v3 or v5 (the KMD's
    leased scene supplies the buffer-manager lists). v1 (template ranges)
    and v2 (the UMD supplies all nine process ranges, the page and block
    lists among them) are refused; the UMD emits neither."""

    def test_parser_refuses_v1_and_v2_under_the_kmd_scene_flag(self):
        compile_run(self, r'''
#define main render_compute_submit_main
#include "apple_agx_g4_render_compute_submit_test.c"
#undef main
#define FLAG APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY
static APPLE_AGX_G4_PARSE_RESULT run(void *d, unsigned bytes, unsigned flags, SPACE *s) {
  APPLE_AGX_G4_SUBMIT_VIEW v; APPLE_AGX_G4_FAILURE f;
  return AppleAgxG4ParseSubmitComputeFlagsEx(d, bytes, bytes, DMA_VA,
      bytes - ((const APPLE_AGX_G4_PRIVATE_HEADER *)d)->HeaderBytes, PREEMPT,
      flags, access_ex, s, &v, &f);
}
int main(void) {
  PACKET p; SPACE s;
  struct { APPLE_AGX_G4_PRIVATE_HEADER_V3 Header; APPLE_AGX_G4_NATIVE_HEADER RH;
           APPLE_AGX_G4_NATIVE_RENDER R; } v3;
  struct { APPLE_AGX_G4_PRIVATE_HEADER_V2 Header; APPLE_AGX_G4_NATIVE_HEADER RH;
           APPLE_AGX_G4_NATIVE_RENDER R; } v2;
  struct { APPLE_AGX_G4_PRIVATE_HEADER Header; APPLE_AGX_G4_NATIVE_HEADER RH;
           APPLE_AGX_G4_NATIVE_RENDER R; } v1;
  make(&p, &s);
  memset(&v3, 0, sizeof(v3)); memset(&v2, 0, sizeof(v2)); memset(&v1, 0, sizeof(v1));
  v3.Header = p.Header.V3;
  v3.Header.V2.Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA;
  v3.Header.V2.Base.HeaderBytes = sizeof(v3.Header);
  v3.Header.V2.Base.CommandBytes = sizeof(v3) - sizeof(v3.Header);
  v3.RH = p.RenderHeader; v3.RH.VdmBarrier = 0u; v3.RH.CdmBarrier = 0u; v3.R = p.Render;
  v2.Header = p.Header.V3.V2;
  v2.Header.Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA;
  v2.Header.Base.HeaderBytes = sizeof(v2.Header);
  v2.Header.Base.CommandBytes = sizeof(v2) - sizeof(v2.Header);
  v2.RH = v3.RH; v2.R = p.Render;
  v1.Header = p.Header.V3.V2.Base;
  v1.Header.Version = APPLE_AGX_G4_PRIVATE_VERSION;
  v1.Header.Reserved = 0u;
  v1.Header.HeaderBytes = sizeof(v1.Header);
  v1.Header.CommandBytes = sizeof(v1) - sizeof(v1.Header);
  v1.RH = v3.RH; v1.R = p.Render;
  /* Without the flag every version parses (non-G3 callers). */
  assert(run(&p, sizeof(p), 0u, &s) == AppleAgxG4ParseOk);
  assert(run(&v3, sizeof(v3), 0u, &s) == AppleAgxG4ParseOk);
  assert(run(&v2, sizeof(v2), 0u, &s) == AppleAgxG4ParseOk);
  assert(run(&v1, sizeof(v1), 0u, &s) == AppleAgxG4ParseOk);
  /* G3: only the leased-scene versions. */
  assert(run(&p, sizeof(p), FLAG, &s) == AppleAgxG4ParseOk);
  assert(run(&v3, sizeof(v3), FLAG, &s) == AppleAgxG4ParseOk);
  assert(run(&v2, sizeof(v2), FLAG, &s) == AppleAgxG4ParseUnsupported);
  assert(run(&v1, sizeof(v1), FLAG, &s) == AppleAgxG4ParseUnsupported);
  assert(run(&v2, sizeof(v2), FLAG | APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT, &s) ==
         AppleAgxG4ParseUnsupported);
  (void)render_compute_submit_main;
  return 0;
}
''', [SHARED / 'src/apple_agx_g4_submit.c'], includes=[SHARED / 'include', ROOT / 'tests'])

    def test_every_g3_render_parse_passes_the_flag(self):
        """Every parse of a UMD envelope passes the flag. The one exception is
        BeginJobAs's reparse of the bound image (next class): its input is
        the KMD's own v2 recomposition, not the UMD envelope."""
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        flags = function(g3, 'AdmissionG4RenderParseFlags')
        self.assertIn('APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY', flags)
        self.assertEqual(len(re.findall(r'AppleAgxG4ParseSubmit(?:Compute)?FlagsEx\(', g3)),
                         len(re.findall(r'ADMISSION_G4_RENDER_PARSE_FLAGS\(adapter\),', g3)) +
                         len(re.findall(r'AdmissionG4BoundRenderParseFlags\(adapter\)', g3)))
        self.assertNotRegex(g3, r'AppleAgxG4ParseSubmit(?:Compute)?Ex\(')


class G3BeginReparseOfBoundImage(unittest.TestCase):
    """EXP3035 (B23A 30.0.3021.0 rejected at validity): every native render
    without a compute prelude was refused in BeginJobAs (refusal 4,
    SchedulerFaulted 0x40000 | line 8236, an engine reset each time).
    The bind (render_backend_image.c) stores the submission as a KMD-composed
    v2 header (AppleAgxG4ComposeHeaderV2, version PROCESS_VA) with the lease
    kept apart in G4Lease; BeginJobAs reparses that v2 header. C10 passed
    KMD_SCENE_ONLY to that reparse too, so the KMD refused its own
    recomposition. The tests above modelled only UMD envelopes."""

    def test_bound_image_is_a_v2_recomposition_with_the_lease_apart(self):
        img = (RENDER / 'src/render_backend_image.c').read_text()
        self.assertRegex(img, r'AppleAgxG4ComposeHeaderV2\(&Image->G4Header,')
        self.assertIn('Image->G4Lease = View->Lease;', img)
        hdr = (SHARED / 'include/apple_agx_g4_submit.h').read_text()
        compose = function(hdr, 'AppleAgxG4ComposeHeaderV2')
        self.assertIn('header->Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA;', compose)

    def test_v2_recomposition_is_refused_by_the_kmd_scene_flag(self):
        """why the bound reparse must not pass the flag: the parser refuses
        exactly the form the bind stores"""
        compile_run(self, r'''
#define main render_compute_submit_main
#include "apple_agx_g4_render_compute_submit_test.c"
#undef main
static APPLE_AGX_G4_PARSE_RESULT run(void *d, unsigned bytes, unsigned flags, SPACE *s) {
  APPLE_AGX_G4_SUBMIT_VIEW v; APPLE_AGX_G4_FAILURE f;
  return AppleAgxG4ParseSubmitComputeFlagsEx(d, bytes, bytes, DMA_VA,
      bytes - ((const APPLE_AGX_G4_PRIVATE_HEADER *)d)->HeaderBytes, PREEMPT,
      flags, access_ex, s, &v, &f);
}
int main(void) {
  PACKET p; SPACE s;
  struct { APPLE_AGX_G4_PRIVATE_HEADER_V2 Header; APPLE_AGX_G4_NATIVE_HEADER RH;
           APPLE_AGX_G4_NATIVE_RENDER R; } bound;
  make(&p, &s);
  memset(&bound, 0, sizeof(bound));
  bound.Header = p.Header.V3.V2;
  bound.Header.Base.Version = APPLE_AGX_G4_PRIVATE_VERSION_PROCESS_VA;
  bound.Header.Base.HeaderBytes = sizeof(bound.Header);
  bound.Header.Base.CommandBytes = sizeof(bound) - sizeof(bound.Header);
  bound.RH = p.RenderHeader; bound.RH.VdmBarrier = 0u; bound.RH.CdmBarrier = 0u; bound.R = p.Render;
  assert(run(&bound, sizeof(bound), APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY, &s) == AppleAgxG4ParseUnsupported);
  assert(run(&bound, sizeof(bound), 0u, &s) == AppleAgxG4ParseOk);
  assert(run(&bound, sizeof(bound), APPLE_AGX_G4_PARSE_RENDER_TA_INDEPENDENT, &s) == AppleAgxG4ParseOk);
  (void)render_compute_submit_main;
  return 0;
}
''', [SHARED / 'src/apple_agx_g4_submit.c'], includes=[SHARED / 'include', ROOT / 'tests'])

    def test_begin_reparse_of_the_bound_v2_header_omits_the_flag_and_requires_the_lease(self):
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        bound = function(g3, 'AdmissionG4BoundRenderParseFlags')
        self.assertIn('& ~APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY', bound)
        self.assertIn('AdmissionG4RenderParseFlags(adapter)', bound)
        begin = function(g3, 'AdmissionGpuvaG3BeginJobAs')
        # the non-compute reparse of the bound v2 header uses the bound flags
        reparse = re.search(r'AppleAgxG4ParseSubmitFlagsEx\(&image->G4Header,(.*?)!= AppleAgxG4ParseOk', begin, re.S)
        self.assertIsNotNone(reparse)
        self.assertIn('AdmissionG4BoundRenderParseFlags(adapter)', reparse.group(1))
        self.assertNotIn('ADMISSION_G4_RENDER_PARSE_FLAGS', reparse.group(1))
        # the v5 path recomposes v5 from the v2 header and the lease: it keeps the flag
        v5 = re.search(r'AppleAgxG4ParseSubmitComputeFlagsEx\(&state->G4ReparseV5,(.*?)&g4_view', begin, re.S)
        self.assertIn('ADMISSION_G4_RENDER_PARSE_FLAGS(adapter)', v5.group(1))
        # what the flag proved at submit is re-proved from the bound image: a render carries a leased scene
        self.assertRegex(begin, r'\(ADMISSION_G4_RENDER_PARSE_FLAGS\(adapter\) & APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY\) &&\s*'
                                r'!image->G4WithCompute && image->G4Lease\.SceneId == 0u')
        # exactly one bound reparse
        self.assertEqual(len(re.findall(r'AdmissionG4BoundRenderParseFlags\(adapter\)', g3)), 1)


class TilerListRestore(unittest.TestCase):
    """U4: the page list and block-list word 0 are KMD-owned and a pure
    function of the manager's VA. While the manager is idle (no started
    scene that has not finished), before a scene starts, the KMD compares
    the words the backed blocks use with that function and rewrites any
    that differ (Asahi writes the same words and changes the lists only with
    no active scene). Odd block-list words have no known owner and are left
    alone; blocks not backed yet are restored when they are."""

    CASE = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "apple_agx_g3_private_storage.h"
int main(void) {
  APPLE_AGX_G3_PRIVATE_MANAGER m; unsigned restored = 99u, i;
  unsigned char *cpu = calloc(1, 0x40000);
  unsigned *page, *block, number;
  assert(cpu);
  memset(&m, 0, sizeof(m));
  m.Generation = 5u; m.Owner = 1u; m.VaBase = 0x1180000000ULL; m.Blocks = 10u;
  m.Extents[0].Offset = 0x0u;     m.Extents[0].Bytes = APPLE_AGX_G4_TVB_HEAP_BLOCKS * 16u;
  m.Extents[1].Offset = 0x20000u; m.Extents[1].Bytes = APPLE_AGX_G4_TVB_HEAP_BLOCKS * 8u;
  page = (unsigned *)(cpu + m.Extents[0].Offset);
  block = (unsigned *)(cpu + m.Extents[1].Offset);
  number = (unsigned)((m.VaBase + APPLE_AGX_G3_PRIVATE_HEAP_VA_OFFSET) >> 15);
  /* A fresh manager's lists as Prepare writes them: nothing to restore. */
  for (i = 0u; i < APPLE_AGX_G4_TVB_HEAP_BLOCKS; ++i) {
    unsigned j;
    block[2u*i] = number + 4u*i;
    for (j = 0u; j < 4u; ++j) page[4u*i+j] = number + 4u*i + j;
  }
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored) && restored == 0u);
  /* Corrupted owned words in the backed prefix are restored. */
  page[7] = 0xdeadbeefu; block[2u*9u] = 0u; page[4u*9u+3u] ^= 1u;
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored) && restored == 3u);
  assert(page[7] == number + 7u && block[18] == number + 36u &&
         page[39] == number + 39u);
  /* Not idle: refused, nothing touched. */
  page[0] = 1u;
  assert(!AppleAgxG3PrivateRestoreLists(cpu, &m, 0, &restored) && restored == 0u);
  assert(page[0] == 1u);
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored) && restored == 1u &&
         page[0] == number);
  /* Words the KMD does not own: odd block-list words stay as they are. */
  block[1] = 0x1234u; block[2u*9u+1u] = 0x5678u;
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored) && restored == 0u);
  assert(block[1] == 0x1234u && block[19] == 0x5678u);
  /* Blocks not backed yet are outside this scene's lists. */
  page[4u*10u] = 7u; block[2u*10u] = 7u;
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored) && restored == 0u);
  assert(page[40] == 7u && block[20] == 7u);
  m.Blocks = 11u;
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored) && restored == 2u);
  /* No manager, or lists too short for the backed blocks: refused. */
  m.Extents[1].Bytes = 11u * 8u - 4u;
  assert(!AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored));
  m.Extents[1].Bytes = APPLE_AGX_G4_TVB_HEAP_BLOCKS * 8u;
  m.Generation = 0u;
  assert(!AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored));
  free(cpu);
  return 0;
}
'''

    def test_restore_rewrites_only_owned_words_while_idle(self):
        compile_run(self, self.CASE, [], includes=[SHARED / 'include'])

    def test_begin_job_restores_before_the_scene_starts(self):
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        begin = function(g3, 'AdmissionGpuvaG3BeginJobAs')
        restore = begin.index('AdmissionG3RestoreManagerLists(')
        self.assertLess(restore, begin.index('private_scene->Started=1u;'))
        helper = function(g3, 'AdmissionG3RestoreManagerLists')
        self.assertIn('AppleAgxG3PrivateRestoreLists(', helper)
        self.assertIn('s->Started && !s->GpuDone', helper)
        self.assertIn('ListRestoredWords', helper)


class TilerListObservationDiagnostic(unittest.TestCase):
    """U4 measurement (diagnostic build APPLE_AGX_G3_DIAG_TILER_LISTS only):
    after every scene retires, partial renders included, the tiler lists of
    its manager are read (never written) and summarized: KMD-owned words
    differing from the KMD function, odd block-list words that are not
    zero, and one hash of all observed words. The receipt decides whether
    extents 0-1 can be mapped GPU read-only. Production builds carry none
    of it (agx_diag_absent feature u4-list-hash)."""

    CASE = r'''
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "apple_agx_g3_private_storage.h"
int main(void) {
  APPLE_AGX_G3_PRIVATE_MANAGER m; APPLE_AGX_G3_PRIVATE_LIST_OBSERVATION a, b;
  unsigned char *cpu = calloc(1, 0x40000), *copy = malloc(0x40000);
  unsigned *page, *block, restored;
  assert(cpu && copy);
  memset(&m, 0, sizeof(m));
  m.Generation = 5u; m.VaBase = 0x1180000000ULL; m.Blocks = 8u;
  m.Extents[0].Bytes = APPLE_AGX_G4_TVB_HEAP_BLOCKS * 16u;
  m.Extents[1].Offset = 0x20000u; m.Extents[1].Bytes = APPLE_AGX_G4_TVB_HEAP_BLOCKS * 8u;
  page = (unsigned *)cpu; block = (unsigned *)(cpu + 0x20000u);
  m.Blocks = APPLE_AGX_G4_TVB_HEAP_BLOCKS;
  assert(AppleAgxG3PrivateRestoreLists(cpu, &m, 1, &restored));
  m.Blocks = 8u;
  memcpy(copy, cpu, 0x40000);
  assert(AppleAgxG3PrivateObserveLists(cpu, &m, &a));
  assert(a.Blocks == 8u && a.OwnedMismatches == 0u && a.OddNonZero == 0u && a.Hash);
  assert(!memcmp(copy, cpu, 0x40000)); /* read-only */
  block[3] = 9u;
  assert(AppleAgxG3PrivateObserveLists(cpu, &m, &b));
  assert(b.OddNonZero == 1u && b.OwnedMismatches == 0u && b.Hash != a.Hash);
  page[31] ^= 0x10u; block[14] = 0u;
  assert(AppleAgxG3PrivateObserveLists(cpu, &m, &b));
  assert(b.OwnedMismatches == 2u && b.OddNonZero == 1u);
  /* Unbacked blocks are outside the scene. */
  page[4u*8u] = 0u; block[2u*8u+1u] = 1u;
  assert(AppleAgxG3PrivateObserveLists(cpu, &m, &b) && b.OwnedMismatches == 2u &&
         b.OddNonZero == 1u);
  m.Generation = 0u;
  assert(!AppleAgxG3PrivateObserveLists(cpu, &m, &b));
  free(cpu); free(copy);
  return 0;
}
'''

    def test_observation_is_read_only_and_classifies_words(self):
        compile_run(self, self.CASE, [], includes=[SHARED / 'include'])

    def test_kmd_observation_exists_only_in_the_diagnostic_build(self):
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        self.assertIn('AppleAgxG3PrivateObserveLists(', g3)
        self.assertIn('L"Wom1TilerListHashReceipt"', g3)
        # Every use sits inside the diagnostic define, in the completion
        # path (scene retired) and in the receipt export.
        stripped, pos, out = g3, 0, []
        opener = '#if defined(APPLE_AGX_G3_DIAG_TILER_LISTS)\n'
        while True:
            start = stripped.find(opener, pos)
            if start < 0:
                out.append(stripped[pos:]); break
            out.append(stripped[pos:start])
            pos = stripped.index('#endif /* APPLE_AGX_G3_DIAG_TILER_LISTS */', start)
        production = ''.join(out)
        for word in ('AppleAgxG3PrivateObserveLists', 'Wom1TilerListHashReceipt',
                     'TilerListRing', 'AdmissionG3ObserveSceneLists'):
            self.assertNotIn(word, production)
        complete = function(g3, 'AdmissionGpuvaG3CompleteJobTimestamp')
        self.assertIn('AdmissionG3ObserveSceneLists(', complete)
        self.assertLess(complete.index('s->GpuDone=1u;'),
                        complete.index('AdmissionG3ObserveSceneLists('))
        self.assertNotIn('APPLE_AGX_G3_DIAG_TILER_LISTS',
                         (RENDER / 'AppleAgxRenderAdmission.vcxproj').read_text())
        private = (RENDER / 'src/gpuva_g3_private.h').read_text()
        self.assertLess(private.index('#if defined(APPLE_AGX_G3_DIAG_TILER_LISTS)'),
                        private.index('TilerListRing;'))
        self.assertNotIn('#define APPLE_AGX_G3_DIAG_TILER_LISTS', g3 + private)

    def test_package_check_knows_the_feature(self):
        import sys
        sys.path.insert(0, str(ROOT / 'tools'))
        import agx_diag_absent
        self.assertEqual(agx_diag_absent.FEATURES['u4-list-hash'],
                         ('Wom1TilerListHashReceipt'.encode('utf-16-le'),))


if __name__ == '__main__':
    unittest.main()
