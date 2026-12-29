"""EXP3286: a refused command is left out; the rest of the execution runs.

WHAT REAL BUG WILL THIS TEST CATCH? One draw the owner refused (E_NOTIMPL,
E_INVALIDARG) ended ExecuteCommandLists: nothing of it was submitted and the
runtime removed the device, so a game went black for one missing draw. The
real ReplayAndSubmit runs here against a scripted owner:
- the commands after a refused one run, are submitted, and no error is set;
- E_FAIL, a faulted context and APPLE_AGX_D3D12_STRICT_REPLAY=1 still stop it;
- clears handed to a refused draw, or behind a refused clear, are not lost,
  nor are the optional-stage binds recorded before them;
- the refused draw takes no deferred query copies; the receipt stays bounded.
OCCLUSION-DEFER: an occlusion resolve may wait only in a list whose later
barriers are all known, and nothing waits into a list with an unknown one.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
ICD = ROOT / 'drivers/apple-agx/windows/icd'

PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <cstdio>
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
typedef unsigned UINT; typedef uint64_t UINT64; typedef int HRESULT; typedef int LONG; typedef long long LONGLONG; typedef void *HANDLE;
#define FALSE 0
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define SUCCEEDED(h) ((h) >= 0)
#define FAILED(h) ((h) < 0)
union LARGE_INTEGER { LONGLONG QuadPart; };
static void QueryPerformanceCounter(LARGE_INTEGER *t) { t->QuadPart = 0; }
static void QueryPerformanceFrequency(LARGE_INTEGER *t) { t->QuadPart = 1; }
static LONG InterlockedIncrement(volatile LONG *v) { return *v = *v + 1; }
static unsigned GetEnvironmentVariableA(const char *n, char *out, size_t size) {
  const char *v = getenv(n); if (!v || strlen(v) >= size) return 0; strcpy(out, v); return (unsigned)strlen(v); }
static std::string trace; static int lines, faulted, dropped;
static void AdmissionUmdDiagnostic(const char *name, HRESULT, const UINT *v, UINT n) {
  if (!strcmp(name, "reject-d3d12-command")) { ++lines; assert(n == 6); trace += v[4] ? "-" : "!"; } }
enum { kCommandCopy, kCommandClear, kCommandClearDepth, kCommandDraw, kCommandDispatch, kCommandGsBind, kCommandHsBind,
       kCommandDsBind, kCommandQuery, kCommandTextureRegionCopy, kCommandIndirectExpand, kCommandResolve, kCommandClearUav,
       kCommandTextureCopy, kQueryResolve, kQueryBegin, AgxWaitPhaseDraw, AgxWaitPhaseDispatch, AgxWaitPhaseOther,
       AgxWaitPhaseSubmit, AgxWaitPhaseQueryResolve, AgxWaitPhaseQueryBegin, AgxWaitPhaseQueryEnd, AgxWaitQueryCommand,
       kDeferredClears = 16, AGX_D3D12_BARRIER_COUNTERS = 2, AGX_D3D12_COPY_RUN_VALUES = 9 };
struct AGX_D3D12_OWNER {}; struct AGX_D3D12_BUFFER {}; struct AGX_D3D12_UAV {}; struct AGX_D3D12_QUERY_HEAP {};
struct AGX_D3D12_RESOLVE_REGION { UINT a, b, c, d, e, f; };
enum { D3D12DDI_RESOLVE_MODE_MIN = 1, D3D12DDI_RESOLVE_MODE_MAX, AgxD3d12ResolveAverage = 0, AgxD3d12ResolveMin, AgxD3d12ResolveMax };
struct AGX_D3D12_TEXTURE_COPY { AGX_D3D12_BUFFER *Texture, *Buffer; UINT64 Level, Layer, X, Y, Width, Height, Depth, Offset, Pitch, SlicePitch, ToBuffer, Plane; };
struct AGX_D3D12_PLANE_POINT { AGX_D3D12_BUFFER *Texture; UINT a, b, c, d, e; };
struct Heap { void *owner; UINT type; };
struct View { Heap *heap; UINT format, level, first_layer, layers; };
/* the script of a command: its name in the trace and the owner's answer */
struct AgxD3d12Copy { char name; HRESULT hr; Heap *dst, *src; UINT64 dst_offset, src_offset, bytes; };
struct AgxD3d12Dispatch { char name; HRESULT hr; };
struct AgxD3d12Clear { char name; HRESULT hr; View rtv; float color[4]; UINT rects; int rect[1]; };
struct AgxD3d12ClearDepth { char name; HRESULT hr; View dsv; UINT flags, stencil, rects; float depth; int rect[1]; };
struct AgxD3d12Pso { UINT gs_dwords, hs_dwords, ds_dwords; };
struct AgxD3d12Draw { char name; HRESULT hr; const AgxD3d12Pso *pso; };
struct AgxD3d12Predicate { int unused; };
struct AgxD3d12TextureCopy { Heap *texture, *buffer; UINT64 level, layer, x, y, width, height, depth, offset, pitch, slice_pitch, to_buffer, plane; };
struct AgxD3d12TextureRegionCopy { Heap *dst, *src; UINT whole_levels, width, height, volume, layers, dst_level, dst_layer, dst_x, dst_y, src_level, src_layer, src_x, src_y, planar, dst_plane, src_plane; };
struct AgxD3d12ClearUav { int view; UINT marker_out, is_float, rects, values[4]; int rect[1]; };
struct AgxD3d12QueryCommand { UINT op, type, index, count; Heap *heap, *dst; UINT64 dst_offset; };
struct AgxD3d12IndirectExpand { int unused; };
struct AgxD3d12Resolve { Heap *dst, *src; UINT dst_x, dst_y, src_x, src_y, width, height, dst_level, dst_layer, src_layer, dst_plane, src_plane, mode, format; };
struct AgxD3d12Device { void *owner; };
struct AgxD3d12CommandQueue { AgxD3d12Device *device; int gpu_wait; void *context; };
struct AgxD3d12JobBarrierRecord { UINT position, type, flags, before, after, id, heap, lo, hi; };
@@COMMAND@@
struct AgxD3d12CommandList { UINT commands; AgxD3d12Device *device; AgxD3d12Command *command; UINT job_barrier_count, job_barriers_lost, resolve_barriers_lost;
  AgxD3d12JobBarrierRecord *job_barriers; UINT barriers[2]; };
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
struct AgxD3d12DrawScratch {}; struct AgxD3d12CopyRuns {};
struct AgxUmdWaitScope { explicit AgxUmdWaitScope(int) {} };
static struct { UINT walks, walked, packs; LONGLONG ticks; } g_heap_walk;
static const int JobHeapBytes = 0, JobHeapResource = 0;
static unsigned JobHeapAlias(const void *h) { return h ? static_cast<const Heap *>(h)->type : 0; }
static AGX_D3D12_BUFFER HeapBuffer(const Heap *) { return {}; }
static AgxD3d12DrawScratch *NewDrawScratch() { static AgxD3d12DrawScratch s; return &s; }
@@NOOPS@@
static int AgxD3d12OwnerCommandRefused(AGX_D3D12_OWNER *) { ++dropped; return !faulted; }
static bool ClearAbsorbEnabled() { return true; }
static HRESULT log(char name, HRESULT hr) { if (SUCCEEDED(hr)) trace += name; return hr; }
static const AgxD3d12Command *g_command;
template <class... T> static HRESULT AgxD3d12OwnerClearRenderTarget(T...) { return log(g_command->clear.name, g_command->clear.hr); }
static HRESULT ReplayDispatch(AGX_D3D12_OWNER *, const AgxD3d12Dispatch &d) { return log(d.name, d.hr); }
static HRESULT AgxD3d12OwnerSubmitAndWait(AGX_D3D12_OWNER *) { trace += "S"; return S_OK; }
static HRESULT AgxD3d12OwnerSubmitForQueue(AGX_D3D12_OWNER *, void *) { trace += "S"; return S_OK; }
static void AgxD3d12OwnerResolveAfterDraw(AGX_D3D12_OWNER *) { trace += "'"; }
static void SetDeviceError(AgxD3d12Device *, HRESULT) { trace += "E"; }
/* OCCLUSION-DEFER: o = what waits is copied, D/N = the next resolve may wait or not, r = the resolve */
static void AgxD3d12OwnerOcclusionOrder(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *b, UINT64, UINT64, int) { trace += b ? "?" : "o"; }
static void AgxD3d12OwnerOcclusionDefer(AGX_D3D12_OWNER *, unsigned allowed) { trace += allowed ? "D" : "N"; }
template <class... T> static HRESULT AgxD3d12OwnerResolveQueries(T...) { trace += "r"; return S_OK; }
@@CODE@@
/* the owner: a refused clear or draw loses what comes after it */
static HRESULT ReplayDraw(AGX_D3D12_OWNER *, const AgxD3d12Draw &d, const AgxD3d12OptionalBinds &o, AgxD3d12DrawScratch *,
                          const AgxD3d12Command *clears = nullptr, UINT count = 0, AgxD3d12ClearAbsorbStats * = nullptr) {
  for (UINT k = 0; k < count; ++k) { const HRESULT hr = log(clears[k].clear.name, clears[k].clear.hr); if (FAILED(hr)) return hr; }
  if (SUCCEEDED(d.hr) && o.gs) trace += o.gs->name;
  return log(d.name, d.hr);
}
@@REPLAY@@
static const AgxD3d12Pso plain = {0, 0, 0}, geometry = {1, 0, 0};
static AgxD3d12Command copy(char n, HRESULT hr = S_OK) { AgxD3d12Command c = {}; c.kind = kCommandDispatch; c.dispatch.name = n; c.dispatch.hr = hr; return c; }
static AgxD3d12Command clear(char n, HRESULT hr = S_OK) { AgxD3d12Command c = {}; c.kind = kCommandClear; c.clear.name = n; c.clear.hr = hr; return c; }
static AgxD3d12Command draw(char n, HRESULT hr = S_OK, const AgxD3d12Pso *p = &plain) { AgxD3d12Command c = {}; c.kind = kCommandDraw; c.draw.name = n; c.draw.hr = hr; c.draw.pso = p; return c; }
static AgxD3d12Command gs(char n) { AgxD3d12Command c = {}; c.kind = kCommandGsBind; c.dispatch.name = n; return c; }
static HRESULT last;
static std::string run(std::vector<AgxD3d12Command> commands) {
  static AGX_D3D12_OWNER owner; 
  AgxD3d12Device device = {&owner}; AgxD3d12CommandQueue queue = {&device, 0, nullptr};
  AgxD3d12CommandList list = {}; list.commands = (UINT)commands.size(); list.device = &device; list.command = commands.data();
  const D3D12DDI_HCOMMANDLIST handle = {&list};
  trace.clear(); last = ReplayAndSubmit(&queue, 1, &handle, nullptr); return trace;
}
static void expect(std::vector<AgxD3d12Command> commands, const char *want, HRESULT hr = S_OK) {
  const std::string got = run(commands);
  if (got != want || last != hr) { fprintf(stderr, "got %s hr %x, want %s\n", got.c_str(), last, want); exit(1); } }
/* two lists of one execution: a resolve in the first, a dispatch in the second */
static void lists(UINT first_lost, UINT resolve_lost, UINT second_lost, UINT query_type, UINT alias, const char *want) {
  static AGX_D3D12_OWNER owner;
  AgxD3d12Device device = {&owner}; AgxD3d12CommandQueue queue = {&device, 0, nullptr};
  Heap queries = {}, dst = {}; queries.type = query_type; dst.type = alias;
  AgxD3d12Command resolve = {}; resolve.kind = kCommandQuery; resolve.query.op = kQueryResolve; resolve.query.count = 1;
  resolve.query.heap = &queries; resolve.query.dst = &dst;
  AgxD3d12Command other = copy('b');
  AgxD3d12CommandList list[2] = {};
  list[0].commands = list[1].commands = 1; list[0].device = list[1].device = &device;
  list[0].command = &resolve; list[1].command = &other;
  list[0].job_barriers_lost = first_lost; list[0].resolve_barriers_lost = resolve_lost; list[1].job_barriers_lost = second_lost;
  const D3D12DDI_HCOMMANDLIST handles[2] = {{&list[0]}, {&list[1]}};
  trace.clear(); last = ReplayAndSubmit(&queue, 2, handles, nullptr);
  if (trace != want || last != S_OK) { fprintf(stderr, "lists got %s, want %s\n", trace.c_str(), want); exit(1); } }
int main(int argc, char **argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "strict") {
    expect({copy('a'), draw('d', E_NOTIMPL), copy('b')}, "a!E", E_NOTIMPL);
    expect({clear('1', E_INVALIDARG), clear('2'), draw('d'), copy('b')}, "!E", E_INVALIDARG);
    return 0;
  }
  expect({copy('a'), draw('d'), copy('b')}, "ad'bS");
  /* OCCLUSION-DEFER: every barrier known; one before the resolve unknown; one after it; a later list's; other queries;
   * a destination another heap may map */
  lists(0, 0, 0, 0, 0, "DrbS");
  lists(1, 0, 0, 0, 0, "oDrbS");
  lists(1, 1, 0, 0, 0, "oNrbS");
  lists(0, 0, 1, 0, 0, "DrobS");
  lists(0, 0, 0, 1, 0, "rbS");
  lists(0, 0, 0, 0, 1, "NrbS");
  assert(!dropped);
  /* the rest runs; the refused draw takes no deferred query copies */
  expect({copy('a'), draw('d', E_NOTIMPL), copy('b')}, "a-bS");
  assert(dropped);
  expect({copy('a', E_INVALIDARG), draw('d')}, "-d'S");
  /* a real failure ends it */
  expect({copy('a'), draw('d', E_FAIL), copy('b')}, "a!E", E_FAIL);
  expect({clear('1'), draw('d', E_FAIL), copy('b')}, "1!E", E_FAIL);
  faulted = 1;
  expect({copy('a'), draw('d', E_INVALIDARG), copy('b')}, "a!E", E_INVALIDARG);
  expect({clear('1'), draw('d', E_INVALIDARG), copy('b')}, "1!E", E_INVALIDARG);
  faulted = 0;
  /* clears before a refused draw stay, also as the list's first commands */
  expect({clear('1'), clear('2'), draw('d', E_NOTIMPL), copy('b')}, "1212-bS");
  /* a refused clear costs only itself; both binds reach the draw */
  expect({clear('1', E_INVALIDARG), clear('2'), draw('d')}, "-2d'S");
  expect({gs('g'), clear('1', E_INVALIDARG), clear('2'), draw('d', S_OK, &geometry)}, "-2gd'S");
  expect({clear('1', E_INVALIDARG), gs('g'), draw('d', S_OK, &geometry)}, "-gd'S");
  /* the next run of clears is deferred again */
  expect({clear('1'), draw('d', E_NOTIMPL), clear('3'), draw('e', E_NOTIMPL), copy('b')}, "11-33-bS");
  /* bounded receipt */
  std::vector<AgxD3d12Command> many(2000, copy('a', E_NOTIMPL));
  lines = 0; run(many); assert(last == S_OK); assert(lines > 200 && lines < 270);
  return 0;
}
'''


class ReplayRefusal(unittest.TestCase):
    def test_replay_leaves_out_only_the_refused_command(self):
        s = DDI.read_text()
        replay = block(s, 'static HRESULT ReplayAndSubmit(').replace(
            'hr = AgxD3d12OwnerClearRenderTarget(', 'g_command = &command; hr = AgxD3d12OwnerClearRenderTarget(')
        code = '\n'.join([block(s, 'struct AgxD3d12OptionalBinds {') + ';', block(s, 'struct AgxD3d12ClearAbsorbStats {') + ';',
                          block(s, 'static bool TakeOptionalBind('), block(s, 'static AgxD3d12OptionalBinds DrawOptionalBinds('),
                          block(s, 'static UINT DeferredClearRun('), block(s, 'static bool ReceiptDue('),
                          block(s, 'static bool StrictReplay()'), block(s, 'static bool CommandSkippable('),
                          block(s, 'static bool CommandRefused(')])
        own = PRELUDE + code
        names = sorted(n for n in set(re.findall(r'\b((?:AgxD3d12|Admission|Descriptor|Free|Replay|Predication)\w+)\(', replay))
                       if not re.search(r'\b%s\(' % n, own) and n != 'ReplayAndSubmit')
        noops = '\n'.join('template <class... T> static %s %s(T...) { return 0; }' % ('UINT' if n == 'AdmissionUmdWaitSerial' else 'int', n) for n in names)
        program = (PRELUDE.replace('@@COMMAND@@', block(s, 'struct AgxD3d12Command {') + ';').replace('@@NOOPS@@', noops)
                   .replace('@@CODE@@', code).replace('@@REPLAY@@', replay))
        with tempfile.TemporaryDirectory(prefix='replay-refusal-') as td:
            source, binary = Path(td) / 't.cpp', Path(td) / 't'
            source.write_text(program)
            r = subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined', '-w', str(source), '-o', str(binary)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[:4000])
            env = {k: v for k, v in os.environ.items() if k != 'APPLE_AGX_D3D12_STRICT_REPLAY'}
            for mode, extra in (('', {}), ('', {'APPLE_AGX_D3D12_STRICT_REPLAY': '0'}),
                                ('strict', {'APPLE_AGX_D3D12_STRICT_REPLAY': '1'})):
                with self.subTest(mode=mode, env=extra):
                    r = subprocess.run([str(binary), mode], capture_output=True, text=True, env={**env, **extra})
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_indirect_records_and_staged_state(self):
        s, owner = DDI.read_text(), OWNER.read_text()
        expand = block(s, 'static HRESULT ReplayIndirectExpand(')
        inner = expand[expand.index('hr = ReplayDispatch(owner, command.dispatch);'):]
        self.assertRegex(inner, r'if \(FAILED\(hr\) && CommandRefused\(owner, hr, i, c, [^{]*\{\s*hr = S_OK;')
        # the heap arrays staged by SetStageHeap live in scratch the replay frees
        refused = block(owner, 'extern "C" int AgxD3d12OwnerCommandRefused(')
        for line in ('unbind_heaps(owner, false);', 'unbind_heaps(owner, true);', 'owner->DrawClears = NULL;',
                     'return !owner->Runtime.DrawTerminal && !AgxWin32AsahiContextFaulted(owner->Context);'):
            self.assertIn(line, refused)
        self.assertIn('memset(&owner->PendingHeaps[s], 0', block(owner, 'static void unbind_heaps('))

    def test_probes_are_strict(self):
        for name in ('agx_d3d12_probe.c', 'agx_d3d12_tiled_probe.c', 'agx_d3d9_probe.c', 'agx_d3d11_fl111_probe.c'):
            text = (ICD / name).read_text()
            main = text[text.index('\nint main('):]
            at = main.index('SetEnvironmentVariableA("APPLE_AGX_D3D12_STRICT_REPLAY", "1");')
            self.assertLess(at, min(main.index(w) for w in ('Create', 'step_logic') if w in main), name)


if __name__ == '__main__':
    unittest.main()
