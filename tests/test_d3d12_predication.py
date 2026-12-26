"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

SetPredication was noted and never applied: a predicated draw, dispatch, copy,
resolve, clear or ExecuteIndirect always ran. Runs the driver's recorder and
replay step: the 64 bits are read once, when the replay reaches the command,
all of them count, "equal to the operation" means not performed, queries,
WriteBufferImmediate, AtomicCopyBuffer, ResolveSubresourceRegion and a later
SetPredication always run, a list starts
without predication, and a list that never uses it records nothing for it.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

DDI = (Path(__file__).resolve().parents[1] / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()

PROGRAM = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#define APIENTRY
#define VOID void
#define S_OK 0
#define E_INVALIDARG -1
#define FAILED(x) ((x) < 0)
typedef unsigned UINT; typedef int HRESULT; typedef int LONG; typedef uint64_t UINT64; typedef int DXGI_FORMAT;
enum { D3D12DDI_RT_BUFFER = 1, D3D12DDI_RT_TEXTURE2D = 3 };
enum D3D12DDI_PREDICATION_OP : int { D3D12DDI_PREDICATION_OP_EQUAL_ZERO = 0, D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO = 1 };
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; }; struct D3D12DDI_HRESOURCE { void *pDrvPrivate; };
struct AgxD3d12Heap { UINT64 gpuva; void *native; unsigned char *data; };
struct AgxD3d12Resource { AgxD3d12Heap *heap; int type; UINT64 gpuva, bytes; };
KINDS
static constexpr UINT kListCommands = 40;
PREDICATE
struct AgxD3d12Command { UINT kind, unpredicated; AgxD3d12Predicate predicate; };
struct AgxD3d12CommandList { UINT type, commands, predicated; UINT64 state; AgxD3d12Command command[kListCommands]; };
static bool IsBundle(const AgxD3d12CommandList *l) { return l->type == 1; }
static LONG InterlockedIncrement(volatile LONG *v) { return *v = *v + 1; }
static UINT errors, reads, boundaries, rejects, active, lines; static HRESULT read_result;
static void ListError(AgxD3d12CommandList *, HRESULT) { ++errors; }
static void AdmissionUmdDiagnostic(const char *s, HRESULT, const UINT *, UINT) { if (!strncmp(s, "reject-", 7)) ++rejects; else ++lines; }
static AgxD3d12Command *AppendCommand(AgxD3d12CommandList *l) { auto *c = &l->command[l->commands++]; memset(c, 0, sizeof(*c)); return c; }
struct AGX_D3D12_BUFFER { AgxD3d12Heap *heap; }; struct AGX_D3D12_OWNER {};
static AGX_D3D12_BUFFER HeapBuffer(AgxD3d12Heap *h) { return {h}; }
static void AgxD3d12OwnerUploadBoundary(AGX_D3D12_OWNER *, int dispatch) { assert(!dispatch); ++boundaries; }
static void AgxD3d12OwnerJobCommand(UINT kind) { active = kind; }
static HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *b, UINT64 offset, UINT bytes, void *to) {
  assert(bytes == 8 && boundaries == reads + 1 && active == kCommandPredicate); ++reads;
  if (read_result) return read_result; memcpy(to, b->heap->data + offset, bytes); return S_OK; }
#define AGX_LIST_STATE(M) (+[](D3D12DDI_HCOMMANDLIST h, D3D12DDI_HRESOURCE, UINT64, D3D12DDI_PREDICATION_OP) { static_cast<AgxD3d12CommandList *>(h.pDrvPrivate)->state |= 1; })
CODE
static AgxD3d12CommandList list; static const D3D12DDI_HCOMMANDLIST h = {&list}; static AGX_D3D12_OWNER owner;
static void reset() { memset(&list, 0, sizeof(list)); errors = reads = boundaries = rejects = 0; }
static void add(UINT kind, UINT unpredicated = 0) { auto *c = AppendCommand(&list); c->kind = kind; c->unpredicated = unpredicated; }
template<class F> static std::vector<UINT> replay(F between) { /* the commands performed */
  std::vector<UINT> ran; bool off = false; HRESULT hr = S_OK;
  for (UINT c = 0; !FAILED(hr) && c < list.commands; ++c) {
    if (PredicationStep(&owner, list.command[c], true, &off, &hr)) { assert(!active); continue; }
    ran.push_back(list.command[c].kind); between(c); }
  return ran; }
static std::vector<UINT> replay() { return replay([](UINT) {}); }
int main() {
  alignas(8) static unsigned char data[64]; AgxD3d12Heap heap = {0x1000, data, data};
  AgxD3d12Resource buffer = {&heap, D3D12DDI_RT_BUFFER, 0x1010, 32}, none = {nullptr, D3D12DDI_RT_BUFFER, 0, 32}, image = {&heap, D3D12DDI_RT_TEXTURE2D, 0x1000, 32};
  const D3D12DDI_HRESOURCE hb = {&buffer}, null = {nullptr}; const auto zero = D3D12DDI_PREDICATION_OP_EQUAL_ZERO, other = D3D12DDI_PREDICATION_OP_NOT_EQUAL_ZERO;
  const UINT work[] = {kCommandCopy, kCommandDispatch, kCommandClear, kCommandTextureCopy, kCommandGsBind, kCommandHsBind, kCommandDsBind, kCommandDraw,
                       kCommandClearDepth, kCommandTextureRegionCopy, kCommandClearUav, kCommandIndirectExpand, kCommandResolve};
  /* every 64-bit value: none, the low and the high half */
  for (UINT64 value : {UINT64(0), UINT64(1), UINT64(1) << 32, UINT64(1) << 63}) for (auto op : {zero, other}) {
    reset(); memset(data, 0xff, sizeof(data)); memcpy(data + 0x18, &value, 8);
    SetPredication(h, hb, 8, op); assert(list.commands == 1 && list.state);
    for (UINT k : work) add(k);
    /* WriteBufferImmediate, AtomicCopyBuffer and the two forms of ResolveSubresourceRegion */
    add(kCommandQuery); for (UINT k : {kCommandClearUav, kCommandCopy, kCommandResolve, kCommandTextureRegionCopy}) add(k, 1);
    const auto ran = replay(); const bool performed = (value == 0) != (op == zero);
    assert(ran.size() == (performed ? 18u : 5u) && reads == 1 && !errors);
    assert(ran[ran.size() - 5] == kCommandQuery && ran.back() == kCommandTextureRegionCopy);
  }
  /* read when the replay reaches it; later writes change nothing; NULL ends it */
  reset(); memset(data, 0, sizeof(data)); add(kCommandCopy); SetPredication(h, hb, 0, zero); add(kCommandDraw); SetPredication(h, hb, 0, other); add(kCommandDispatch);
  add(kCommandClear); SetPredication(h, hb, 0, zero); add(kCommandResolve); SetPredication(h, null, 0, zero); add(kCommandClearDepth);
  auto ran = replay([&](UINT c) { data[0x10] = c == 0 ? 1 : 0; });
  assert((ran == std::vector<UINT>{kCommandCopy, kCommandDraw, kCommandDispatch, kCommandClear, kCommandClearDepth}) && reads == 3);
  /* the default NULL of every new list, and a second NULL, record nothing */
  reset(); SetPredication(h, null, 0, zero); assert(!list.commands && list.state && !errors);
  SetPredication(h, hb, 0, zero); SetPredication(h, null, 0, zero); SetPredication(h, null, 0, zero); assert(list.commands == 2);
  /* a bundle cannot set it: its commands are replayed into the caller's list */
  reset(); list.type = 1; SetPredication(h, hb, 0, zero); assert(!list.commands && !errors);
  /* what cannot be read is a list error, not a silent guess */
  const D3D12DDI_HRESOURCE bad[] = {{&none}, {&image}}; reset();
  for (auto b : bad) SetPredication(h, b, 0, zero);
  SetPredication(h, hb, 4, zero); SetPredication(h, hb, 32, zero); SetPredication(h, hb, ~7ull, zero); SetPredication(h, hb, 0, D3D12DDI_PREDICATION_OP(2));
  assert(errors == 6 && !list.commands); SetPredication(h, hb, 24, zero); assert(errors == 6 && list.commands == 1);
  list.commands = kListCommands; SetPredication(h, hb, 0, zero); assert(errors == 7);
  /* a failed read stops the replay and is named */
  reset(); SetPredication(h, hb, 0, zero); add(kCommandDraw); read_result = -5; assert(replay().empty() && reads == 1 && rejects == 1);
  /* a predicate in every frame does not flood the trace; its failure is always named */
  read_result = 0; lines = 0; for (UINT i = 0; i < 2000; ++i) replay(), boundaries = reads = 0;
  assert(lines > 200 && lines < 270); read_result = -5; rejects = 0;
  for (UINT i = 0; i < 300; ++i) replay(), boundaries = reads = 0; assert(rejects == 300);
}
'''


class Predication(unittest.TestCase):
    def test_record_and_replay(self):
        kinds = DDI[DDI.index('enum : UINT { kCommandCopy = 1'):]
        kinds = kinds[:kinds.index('};') + 2]
        code = '\n'.join(block(DDI, m) for m in ('static bool ReceiptDue(', 'static VOID APIENTRY SetPredication(', 'static bool PredicationStep('))
        source = PROGRAM.replace('KINDS', kinds, 1).replace('PREDICATE', block(DDI, 'struct AgxD3d12Predicate {') + ';', 1).replace('CODE', code, 1)
        with tempfile.TemporaryDirectory(prefix='d3d12-predication-') as tmp:
            path, binary = Path(tmp) / 'a.cpp', Path(tmp) / 'a'
            path.write_text(source)
            built = subprocess.run([os.environ.get('CC', 'clang'), '-x', 'c++', '-std=c++17', '-fsanitize=address,undefined',
                                    '-fno-sanitize-recover=all', str(path), '-lc++', '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-4000:])
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stderr[-3000:])

    def test_replay_uses_it(self):
        replay = block(DDI, 'static HRESULT ReplayAndSubmit(')
        loop = replay.index('for (UINT c = 0; SUCCEEDED(hr) && c < list->commands; ++c) {')
        start, step = replay.index('bool predicated = false;'), replay.index('if (PredicationStep(')
        # per list; after the barriers before the command, before clears are handed to a draw or anything is done
        self.assertLess(replay.index('for (UINT i = 0; lists && i < count; ++i) {\n        auto *list = static_cast<AgxD3d12CommandList'), start)
        self.assertLess(start, loop)
        self.assertLess(replay.index('ReplayResolveBarrier('), step)
        self.assertLess(loop, step)
        for later in ('DeferredClearRun(', 'AgxD3d12OwnerCopy(', 'AgxD3d12OwnerUploadBoundary('):
            self.assertLess(step, replay.index(later))
        self.assertIn('list->predicated = 0;', block(DDI, 'static VOID APIENTRY ResetCommandList('))
        self.assertIn('pfnSetPredication, SetPredication);', DDI)
        # only the calls Microsoft's list of operations that can be predicated leaves out
        for name in ('WriteBufferImmediate', 'ResolveSubresourceRegion', 'AtomicCopyBufferRegion'):
            self.assertEqual(block(DDI, f'static VOID APIENTRY {name}(').count('unpredicated = 1;'), 1, name)
        self.assertEqual(DDI.count('unpredicated = 1;'), 3)


if __name__ == '__main__':
    unittest.main()
