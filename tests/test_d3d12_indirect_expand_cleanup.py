"""WHAT REAL BUG WILL THIS TEST CATCH? ReplayIndirectExpand frees the command
array of its scratch list on every way out. After a failed read of the
arguments, or a failed allocation for them, nobody had written that pointer:
HeapFree got whatever the heap block held before. The real function runs here
(without the loop over the records, which a failure never enters) on a heap
that hands out dirty blocks and stops at a pointer it did not hand out.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

DDI = Path(__file__).resolve().parents[1] / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
PROGRAM = r'''
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
typedef unsigned UINT; typedef uint64_t UINT64; typedef int HRESULT; typedef size_t SIZE_T; typedef void *HANDLE;
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000e)
#define SUCCEEDED(h) ((h) >= 0)
#define FAILED(h) ((h) < 0)
#define HEAP_ZERO_MEMORY 8u
enum { D3D12DDI_COMMAND_LIST_TYPE_DIRECT };
static std::set<void *> live;
static int allocation, fail_allocation, bad_free;
static HANDLE GetProcessHeap() { return nullptr; }
static void *HeapAlloc(HANDLE, UINT flags, SIZE_T bytes) {
  if (++allocation == fail_allocation) return nullptr;
  void *p = malloc(bytes); memset(p, flags & HEAP_ZERO_MEMORY ? 0 : 0xa5, bytes); live.insert(p); return p; }
static int HeapFree(HANDLE, UINT, void *p) { if (!live.erase(p)) { ++bad_free; return 0; } free(p); return 1; }
struct AGX_D3D12_OWNER {}; struct AGX_D3D12_BUFFER {}; struct Heap {};
struct AgxD3d12DrawScratch {};
struct AgxD3d12CommandList;
struct AgxD3d12CommandSignature { UINT kind, arguments, stride, record_bytes; };
struct AgxD3d12IndirectState;
struct AgxD3d12CommandList { UINT type; void *command; UINT capacity, commands; void *bundle; UINT bundle_bytes, bundle_capacity;
  AgxD3d12IndirectState *indirect_states; UINT indirect_state_count, indirect_state_capacity;
  void *job_barriers; UINT job_barrier_count, job_barrier_capacity;
  void *heap_ranges; UINT heap_range_count, heap_range_capacity, replay; };
struct AgxD3d12IndirectState { AgxD3d12CommandSignature signature; AgxD3d12CommandList list; };
struct AgxD3d12Indirect { Heap *args, *count; UINT64 args_offset, count_offset; UINT max_count; };
struct AgxD3d12IndirectExpand { UINT state; AgxD3d12Indirect indirect; };
static AGX_D3D12_BUFFER HeapBuffer(const Heap *) { return {}; }
static HRESULT read_result;
static HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *, AGX_D3D12_BUFFER *, UINT64, UINT, void *) { return read_result; }
static void CopyListState(AgxD3d12CommandList *to, const AgxD3d12CommandList *from) { *to = *from; }
static void FreeDrawScratch(AgxD3d12DrawScratch *) {}
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *, UINT) {}
@@EXPAND@@
static void expect(const char *name, int fail, HRESULT read, HRESULT want) {
  AGX_D3D12_OWNER owner; Heap heap; int commands_of_the_list = 0;
  AgxD3d12IndirectState state = {}; state.signature = {1u, 1u, 16u, 16u}; state.list.command = &commands_of_the_list;
  AgxD3d12CommandList list = {}; list.indirect_states = &state; list.indirect_state_count = 1;
  AgxD3d12IndirectExpand expand = {}; expand.indirect.args = &heap; expand.indirect.max_count = 4;
  allocation = bad_free = 0; fail_allocation = fail; read_result = read;
  const HRESULT hr = ReplayIndirectExpand(&owner, &list, expand);
  if (hr != want || bad_free || !live.empty()) {
    fprintf(stderr, "%s: hr %x, %d frees of a foreign pointer, %zu blocks left\n", name, hr, bad_free, live.size()); exit(1); } }
int main() {
  expect("all right", 0, S_OK, S_OK);
  expect("the read of the arguments fails", 0, E_FAIL, E_FAIL);
  expect("no memory for the arguments", 1, S_OK, E_OUTOFMEMORY);
  expect("no memory for the scratch list", 2, S_OK, E_OUTOFMEMORY);
}
'''


class IndirectExpandCleanup(unittest.TestCase):
    def test_a_failure_frees_only_what_was_allocated(self):
        expand = block(DDI.read_text(), 'static HRESULT ReplayIndirectExpand(')
        start = expand.index('        const D3D12DDI_HCOMMANDLIST handle = {scratch};')
        end = expand.index('        if (scratch && scratch->command) HeapFree(')
        self.assertIn('for (UINT i = 0; SUCCEEDED(hr) && i < count; ++i) {', expand[start:end])
        with tempfile.TemporaryDirectory(prefix='indirect-expand-') as td:
            source, binary = Path(td) / 't.cpp', Path(td) / 't'
            source.write_text(PROGRAM.replace('@@EXPAND@@', expand[:start] + expand[end:]))
            r = subprocess.run(['clang++', '-std=c++17', '-fsanitize=address,undefined', '-w', str(source), '-o', str(binary)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[:4000])
            r = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
