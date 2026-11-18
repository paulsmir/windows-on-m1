"""R1 (EXP2719): the must-complete mark of a creation issued inside the D3D12
ExecuteCommandLists replay.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- the mark is set only between the entry and the exit of ReplayAndSubmit, on
  the replay thread, and never by a Create DDI; a creation another thread
  issues meanwhile is unmarked; without the KMD's feature bit nothing is ever
  marked (a KMD without the feature refuses a nonzero intent word);
- the screen puts the mark into the private data of the creation, the KMD
  reads it from the validated private data and hands it to the pool, and the
  KMD publishes the feature only while the pool runs with the reserve.
Host execution of the extracted functions, plus source-contract (wiring)
tests that only read source text and are named and documented as such; not a
Windows build.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_umd_persistent_residency import function

ROOT = Path(__file__).resolve().parents[1]
AGX = ROOT / 'drivers/apple-agx'
SCREEN = AGX / 'render-admission/umd/src/umd_win32_screen.c'
DDI = AGX / 'd3d12/agx_d3d12_ddi.cpp'
OWNER = AGX / 'mesa/winsys/agx_d3d12_windows.cpp'

HARNESS = r"""
#include <cassert>
#include <cstddef>
typedef int BOOL; typedef long LONG; typedef unsigned UINT; typedef void VOID;
typedef unsigned long DWORD;
#define TRUE 1
#define FALSE 0
extern "C" {
#include "render_win32_transport.h"
}
struct ADAPTER { AGX_WIN32_DEVICE_INFO DeviceInfo; };
struct ADMISSION_UMD_DEVICE { volatile LONG ReplayThread; UINT ReplayDepth; ADAPTER *Adapter; };
static DWORD thread = 0x1234;
static DWORD GetCurrentThreadId() { return thread; }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { LONG o = *p; if (o == c) *p = v; return o; }
@@FUNCTIONS@@
int main() {
  ADAPTER adapter = {};
  ADMISSION_UMD_DEVICE d = {}, other = {};
  d.Adapter = other.Adapter = &adapter;
  const APPLE_AGX_U32 mark = ADMISSION_WIN32_ALLOCATION_INTENT_MUST_COMPLETE;
  adapter.DeviceInfo.Features = AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE;
  // outside a replay (the Create DDIs): never marked
  assert(AdmissionUmdScreenCreateIntent(&d) == 0);
  AdmissionUmdScreenReplayScope(&d, TRUE);
  assert(AdmissionUmdScreenCreateIntent(&d) == mark);
  // another device of the process is not in a replay
  assert(AdmissionUmdScreenCreateIntent(&other) == 0);
  // another thread creating while this one replays is not marked
  thread = 0x5678;
  assert(AdmissionUmdScreenCreateIntent(&d) == 0);
  thread = 0x1234;
  // nesting: the mark lasts until the outermost exit
  AdmissionUmdScreenReplayScope(&d, TRUE);
  AdmissionUmdScreenReplayScope(&d, FALSE);
  assert(AdmissionUmdScreenCreateIntent(&d) == mark && d.ReplayDepth == 1);
  AdmissionUmdScreenReplayScope(&d, FALSE);
  assert(AdmissionUmdScreenCreateIntent(&d) == 0 && d.ReplayThread == 0 && d.ReplayDepth == 0);
  // an unbalanced exit does not wrap the depth
  AdmissionUmdScreenReplayScope(&d, FALSE);
  assert(d.ReplayDepth == 0 && AdmissionUmdScreenCreateIntent(&d) == 0);
  AdmissionUmdScreenReplayScope(nullptr, TRUE);
  // new UMD + old KMD (no feature bit): the word stays 0 inside a replay
  adapter.DeviceInfo.Features = AGX_WIN32_DEVICE_FEATURES_KNOWN & ~AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE;
  AdmissionUmdScreenReplayScope(&d, TRUE);
  assert(AdmissionUmdScreenCreateIntent(&d) == 0);
  d.Adapter = nullptr;
  assert(AdmissionUmdScreenCreateIntent(&d) == 0);
  AdmissionUmdScreenReplayScope(&d, FALSE);
  return 0;
}
"""

LAYOUT = r"""
#include "render_win32_transport.h"
#include <stddef.h>
_Static_assert(sizeof(ADMISSION_WIN32_ALLOCATION_CREATE) == 24 + sizeof(ADMISSION_ALLOCATION_DESCRIPTION), "size");
_Static_assert(offsetof(ADMISSION_WIN32_ALLOCATION_CREATE, Reserved) == 16, "intent word");
_Static_assert(offsetof(ADMISSION_WIN32_ALLOCATION_CREATE, Allocation) == 24, "description");
_Static_assert(sizeof(ADMISSION_ALLOCATION_DESCRIPTION) == @@DESCRIPTION@@, "description size");
_Static_assert(offsetof(AGX_WIN32_DEVICE_INFO, Features) == sizeof(AGX_WIN32_DEVICE_INFO) - 8, "features");
int probe(void) { return (int)sizeof(ADMISSION_WIN32_ALLOCATION_CREATE); }
"""

RESERVE_CALL = """if (!AdmissionMemoryPoolReserveEx(context, aligned,
            (BOOLEAN)((AdmissionWin32AllocationCreateIntent(
                 info->pPrivateDriverData, info->PrivateDriverDataSize) &
             ADMISSION_WIN32_ALLOCATION_INTENT_MUST_COMPLETE) != 0u))) {"""

PUBLISH = """    if (AdmissionMemoryPoolMustCompleteReserve(context))
      info->Features |= AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE;"""


D2_HARNESS = r"""
#include <assert.h>
#include <stddef.h>
#include "apple_agx_win32_device_info.h"
typedef unsigned char BOOLEAN;
#define TRUE 1
#define FALSE 0
#define _Use_decl_annotations_
#define _In_opt_
#define UNREFERENCED_PARAMETER(P) (void)(P)
typedef struct { struct { unsigned long long EmergencyTarget; } Slabs; } ADMISSION_POOL_RUNTIME;
typedef struct { void *PoolDemand; } ADMISSION_CONTEXT;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
static int locks;
static void *AdmissionMemoryPoolLock(ADMISSION_CONTEXT *c) {
  if (c == NULL || c->PoolDemand == NULL) return NULL;
  ++locks; return c->PoolDemand;
}
static void AdmissionMemoryPoolUnlock(ADMISSION_CONTEXT *c) { (void)c; --locks; }
@@POOL@@
#endif
@@STUB@@
static unsigned publish(ADMISSION_CONTEXT *context) {
  struct { unsigned Features; } value = { 0u }, *info = &value;
@@PUBLISH@@
  return info->Features;
}
int main(void) {
  ADMISSION_POOL_RUNTIME pool = { { 32ULL } };   /* reserve configured */
  ADMISSION_CONTEXT context = { &pool }, none = { NULL };
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* the build with the pool: reserve <=> feature */
  assert(publish(&context) == AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE);
  pool.Slabs.EmergencyTarget = 0ULL;             /* Wom1PoolMustCompleteReserve=0 */
  assert(publish(&context) == 0u);
  assert(publish(&none) == 0u && locks == 0);    /* pool not started */
#else
  /* the build without the pool: no reserve can exist, nothing is published */
  assert(publish(&context) == 0u && publish(&none) == 0u);
#endif
  return 0;
}
"""


def block(text, start):
    begin = text.index(start)
    return text[begin:text.index('\n}\n', begin) + 3]


class MustCompleteMark(unittest.TestCase):
    def test_mark_only_inside_the_replay_on_the_replay_thread(self):
        screen = SCREEN.read_text()
        scope = block(screen, 'VOID AdmissionUmdScreenReplayScope(ADMISSION_UMD_DEVICE *Device, BOOL Enter) {')
        intent = function(screen, 'AdmissionUmdScreenCreateIntent')
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 'mark.cpp', Path(tmp) / 'mark'
            src.write_text(HARNESS.replace('@@FUNCTIONS@@', scope + '\n' + intent))
            built = subprocess.run(
                ['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                 '-fsanitize=address,undefined',
                 '-I', str(AGX / 'render-admission/include'),
                 '-I', str(AGX / 'shared/include'), str(src), '-o', str(exe)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)

    def test_scope_placement_and_creation_sites_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it reads the text of
        the D3D12 DDI, the owner and the screen. The scope's behaviour (which
        thread is marked, nesting, the feature bit) runs on the host in
        test_mark_only_inside_the_replay_on_the_replay_thread.
        D3 (cross-review of R1): AgxD3d12OwnerStageUploads records GPU copies
        into the context's compute batch before the replay; the batch, its
        encoder and its pools are class buffers created lazily there, and a
        refusal faults the context exactly like one inside the replay. One
        scope in ExecuteCommandLists therefore covers StageUploads and
        ReplayAndSubmit, inside the owner lock, and ends before the unlock.
        """
        ddi = DDI.read_text()
        replay = block(ddi, 'static HRESULT ReplayAndSubmit(')
        execute = block(ddi, 'static VOID APIENTRY ExecuteCommandLists(')
        scope = 'ReplayCreationScope replay_creations(owner);'
        self.assertEqual(ddi.count('ReplayCreationScope replay_creations('), 1)
        self.assertEqual(replay.count('ReplayCreationScope'), 0)
        self.assertIn(scope, execute)
        # entered under the owner lock, before the upload staging and the
        # replay; left by the destructor at the end of its block (no explicit
        # exit a return could skip), after the submission and the
        # pfnSetErrorCb call inside ReplayAndSubmit, and before the unlock
        order = ['AgxD3d12OwnerLock(owner);', '    {\n', scope,
                 'AgxD3d12OwnerStageUploads(owner);',
                 'replay_status = ReplayAndSubmit(queue, count, lists);',
                 '    }\n    AgxD3d12OwnerMeasureHeapStaging(owner, FALSE);',
                 'AgxD3d12OwnerUnlock(owner);']
        at = [execute.index(text, execute.index('AgxD3d12OwnerLock(owner);')) for text in order]
        self.assertEqual(at, sorted(at))
        between = execute[at[2]:at[5]]
        self.assertNotIn('return', between)
        self.assertEqual(between.count('{'), between.count('}'))
        self.assertIn('pfnSetErrorCb(device->runtime, hr);', replay)
        self.assertEqual(ddi.count('AgxD3d12OwnerReplayScope('), 2)
        raii = ddi[ddi.index('struct ReplayCreationScope {'):]
        raii = raii[:raii.index('\n};\n')]
        self.assertIn('AgxD3d12OwnerReplayScope(owner, TRUE); }', raii)
        self.assertIn('~ReplayCreationScope() { AgxD3d12OwnerReplayScope(owner, FALSE); }', raii)
        # the comment at the mark's mechanism names where it is set now
        mechanism = SCREEN.read_text()
        mechanism = mechanism[mechanism.index('/* R1 (EXP2719): the must-complete mark, by mechanism.'):]
        mechanism = mechanism[:mechanism.index('VOID AdmissionUmdScreenReplayScope(')]
        self.assertIn('ExecuteCommandLists', mechanism)
        self.assertIn('AgxD3d12OwnerStageUploads', mechanism)
        owner = OWNER.read_text()
        self.assertEqual(owner.count('AdmissionUmdScreenReplayScope('), 1)
        self.assertIn('if (owner) AdmissionUmdScreenReplayScope(&owner->Runtime, enter);',
                      block(owner, 'extern "C" void AgxD3d12OwnerReplayScope('))
        screen = SCREEN.read_text()
        self.assertEqual(screen.count('InterlockedExchange(&Device->ReplayThread'), 2)
        for name, receiver in (('static int AdmissionUmdScreenCreateClassBufferImpl(', 'device'),
                               ('HRESULT AdmissionUmdScreenNewCanonical(', 'Device')):
            body = block(screen, name)
            line = 'description.Reserved[0] = AdmissionUmdScreenCreateIntent(%s);' % receiver
            self.assertIn(line, body)
            self.assertLess(body.index(line), body.index('pfnAllocateCb('))
        self.assertEqual(screen.count('AdmissionUmdScreenCreateIntent('), 3)
        # the D3D12 DDI's own heap creation (a Create DDI) builds its private
        # data itself and leaves the word 0
        heap = ddi[ddi.index('ADMISSION_WIN32_ALLOCATION_CREATE create = {};'):]
        heap = heap[:heap.index('pfnAllocateCb')]
        self.assertNotIn('Reserved', heap)

    def test_kmd_mark_and_feature_publication_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it asserts on the
        text of allocation_windows.c, lifecycle.c, the device-info header and
        the screen validator, so it catches a deleted or moved line. The
        behaviour is executed elsewhere: the parser and the pool call in
        test_g4_segment_placement_replay, the publication for both builds in
        test_no_publisher_no_reserve_one_build_condition.
        """
        allocation = (AGX / 'render-admission/src/allocation_windows.c').read_text()
        self.assertEqual(allocation.count('AdmissionMemoryPoolReserve('), 0)
        self.assertIn(RESERVE_CALL, allocation)
        lifecycle = (AGX / 'render-admission/src/lifecycle.c').read_text()
        self.assertIn(PUBLISH, lifecycle)
        self.assertEqual(lifecycle.count('AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE'), 1)
        info = (AGX / 'shared/include/apple_agx_win32_device_info.h').read_text()
        self.assertIn('#define AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE 0x80u', info)
        known = info[info.index('#define AGX_WIN32_DEVICE_FEATURES_KNOWN'):]
        self.assertIn('AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE', known[:known.index(')\n')])
        # an older UMD refuses a device info with a feature bit it does not
        # know (existing rule): mixing it with this KMD needs the switch at 0
        screen = (AGX / 'mesa/winsys/agx_win32_screen.c').read_text()
        self.assertIn('(Info->Features & ~AGX_WIN32_DEVICE_FEATURES_KNOWN) != 0u', screen)

    def test_no_publisher_no_reserve_one_build_condition(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        D2 (cross-review of R1): a build or configuration that never publishes
        AGX_WIN32_DEVICE_FEATURE_MUST_COMPLETE_RESERVE must never hold the
        64 MiB reserve, and the other way round. One condition decides both:
        the pool's EmergencyTarget, which exists only in the build that has
        the pool (APPLE_AGX_GPUVA_G3_QUALIFICATION) and is 0 under
        Wom1PoolMustCompleteReserve=0. The publication carries no build
        condition of its own; without the pool the same call is FALSE.
        Behavioural part: the extracted pool function, the extracted non-pool
        definition and the extracted publication lines run on the host for
        both builds; pool_windows.c is preprocessed for both builds.
        Source-contract (wiring) part: where those lines sit in lifecycle.c
        and that nothing else assigns the target. Not a Windows build.
        """
        import re
        render = AGX / 'render-admission'
        pool = (render / 'src/pool_windows.c').read_text()
        header = (render / 'include/render_admission.h').read_text()
        lifecycle = (render / 'src/lifecycle.c').read_text()
        # wiring: the publication is not under a preprocessor condition
        before = lifecycle[:lifecycle.index(PUBLISH)]
        depth = len(re.findall(r'^#if', before, re.M)) - len(re.findall(r'^#endif', before, re.M))
        self.assertEqual(depth, 0)
        # wiring: one writer of the target in the driver, the pool start
        writers = [str(path.relative_to(AGX)) for path in sorted(AGX.rglob('*.[ch]'))
                   if '/tests/' not in str(path)
                   and re.search(r'EmergencyTarget\s*=[^=]', path.read_text(errors='replace'))]
        self.assertEqual(writers, ['render-admission/src/pool_windows.c'])
        marker = '#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)\n/* R1 D2:'
        self.assertEqual(header.count(marker), 1)
        stub = header[header.index(marker):]
        stub = stub[:stub.index('#endif\n') + 7]
        published = block(pool, '_Use_decl_annotations_ BOOLEAN AdmissionMemoryPoolMustCompleteReserve(')
        harness = D2_HARNESS.replace('@@POOL@@', published).replace('@@STUB@@', stub) \
                            .replace('@@PUBLISH@@', PUBLISH)
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / 'd2.c').write_text(harness)
            (tmp / 'render_admission.h').write_text('')
            (tmp / 'apple_agx_g3_tvb.h').write_text('')
            for define in ([], ['-DAPPLE_AGX_GPUVA_G3_QUALIFICATION=1']):
                exe = tmp / 'd2'
                built = subprocess.run(
                    ['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', *define,
                     '-I', str(AGX / 'shared/include'), str(tmp / 'd2.c'), '-o', str(exe)],
                    capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, built.stderr)
                ran = subprocess.run([str(exe)], capture_output=True, text=True)
                self.assertEqual(ran.returncode, 0, ran.stderr)
                # the pool translation unit itself, for this build
                unit = subprocess.run(
                    ['clang', '-E', '-P', *define, '-I', str(tmp),
                     str(render / 'src/pool_windows.c')], capture_output=True, text=True)
                self.assertEqual(unit.returncode, 0, unit.stderr)
                if define:
                    self.assertIn('EmergencyTarget', unit.stdout)
                    self.assertIn('AdmissionPoolSlabEmergencyRefill', unit.stdout)
                else:
                    self.assertEqual(unit.stdout.strip(), '')

    def test_private_data_layout_is_the_same_for_every_umd_flavour(self):
        """ARM64, x64 and WOW64 x86 UMDs and the ARM64 KMD share the struct."""
        flags = ['-std=c11', '-fsyntax-only', '-ffreestanding', '-Wall', '-Wextra', '-Werror',
                 '-I', str(AGX / 'render-admission/include'), '-I', str(AGX / 'shared/include')]
        with tempfile.TemporaryDirectory() as tmp:
            sizes = set()
            for size in range(8, 257, 8):
                src = Path(tmp) / 'size.c'
                src.write_text(LAYOUT.replace('@@DESCRIPTION@@', str(size)))
                if subprocess.run(['clang', *flags, str(src)], capture_output=True).returncode == 0:
                    sizes.add(size)
            self.assertEqual(len(sizes), 1, sizes)
            src = Path(tmp) / 'layout.c'
            src.write_text(LAYOUT.replace('@@DESCRIPTION@@', str(sizes.pop())))
            for target in ('aarch64-pc-windows-msvc', 'x86_64-pc-windows-msvc',
                           'i686-pc-windows-msvc'):
                built = subprocess.run(['clang', '--target=' + target, *flags, str(src)],
                                       capture_output=True, text=True)
                self.assertEqual(built.returncode, 0, target + '\n' + built.stderr)


if __name__ == '__main__':
    unittest.main()
