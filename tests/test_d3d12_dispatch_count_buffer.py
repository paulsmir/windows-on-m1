"""ExecuteIndirect with a dispatch signature and a count buffer (D3D12 conformance, class C).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- ReplayDispatch passed the count buffer to AgxD3d12OwnerDispatch, which refuses any
  CountBuffer (E_INVALIDARG): the whole ExecuteIndirect call failed. Learn
  (ID3D12GraphicsCommandList::ExecuteIndirect) runs min(MaxCommandCount, count) commands.
  The draw path already honours the count (indirect_draw_count); dispatch did not.
- A count larger than MaxCommandCount must not raise the launches; a zero count must
  launch nothing (no Dispatch event, no split job); a misaligned count offset or a failed
  read must not launch on stale or unknown counts.
- The count must be read before the split arm and the Dispatch event, so the per-dispatch
  join (E4) never sees an event for zero commands.
"""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DDI = (ROOT / "drivers" / "apple-agx" / "d3d12" / "agx_d3d12_ddi.cpp").read_text()
OWNER = (ROOT / "drivers" / "apple-agx" / "mesa" / "winsys" / "agx_d3d12_windows.cpp").read_text()


def function(source, head):
    start = source.index(head)
    brace = source.index("{", source.index(")", start))
    depth, index = 1, brace + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[start:index]


HARNESS = r"""
#include <cassert>
#include <cstdio>
#include <cstring>
typedef int HRESULT; typedef unsigned UINT;
#define S_OK 0
#define E_INVALIDARG ((HRESULT)0x80070057)
#define DXGI_ERROR_DEVICE_HUNG ((HRESULT)0x887A0006)
#define FAILED(h) ((h) < 0)
struct AGX_D3D12_OWNER { int unused; };
struct AGX_D3D12_BUFFER { void *Resource; unsigned long long Bytes; };
struct AGX_D3D12_INDIRECT {
  const AGX_D3D12_BUFFER *Buffer; unsigned long long Offset; unsigned Stride, MaxCount;
  const AGX_D3D12_BUFFER *CountBuffer; unsigned long long CountOffset;
};
static UINT stored; static int reads; static bool read_fails;
static HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *, unsigned long long offset,
                                       unsigned bytes, void *data) {
  ++reads; assert(bytes == 4u && (offset & 3u) == 0u);
  if (read_fails) return DXGI_ERROR_DEVICE_HUNG;
  memcpy(data, &stored, 4); return S_OK;
}
BODY
int main() {
  AGX_D3D12_OWNER owner = {};
  AGX_D3D12_BUFFER args = {&owner, 4096}, count = {&owner, 64};
  bool none = true;
  /* no count buffer: untouched, nothing read */
  AGX_D3D12_INDIRECT in = {&args, 0, 12, 5, nullptr, 0};
  assert(ApplyDispatchCount(&owner, &in, &none) == S_OK && !none && in.MaxCount == 5 && reads == 0);
  /* count below MaxCommandCount limits the launches */
  stored = 3; in = {&args, 0, 12, 5, &count, 8};
  assert(ApplyDispatchCount(&owner, &in, &none) == S_OK && !none && in.MaxCount == 3 && !in.CountBuffer && reads == 1);
  /* count above MaxCommandCount never raises it */
  stored = 9; in = {&args, 0, 12, 5, &count, 8};
  assert(ApplyDispatchCount(&owner, &in, &none) == S_OK && !none && in.MaxCount == 5 && !in.CountBuffer);
  /* zero commands: nothing launches */
  stored = 0; in = {&args, 0, 12, 5, &count, 0};
  assert(ApplyDispatchCount(&owner, &in, &none) == S_OK && none && in.MaxCount == 0);
  /* misaligned count offset: refused without a read */
  reads = 0; in = {&args, 0, 12, 5, &count, 2};
  assert(ApplyDispatchCount(&owner, &in, &none) == E_INVALIDARG && reads == 0);
  /* failed read: propagated, never launched on an unknown count */
  read_fails = true; in = {&args, 0, 12, 5, &count, 4};
  assert(ApplyDispatchCount(&owner, &in, &none) == DXGI_ERROR_DEVICE_HUNG && in.CountBuffer);
  std::puts("COUNT_OK");
  return 0;
}
"""


class DispatchCountBufferTests(unittest.TestCase):
    def test_count_rule_on_the_real_code(self):
        body = function(DDI, "static HRESULT ApplyDispatchCount(")
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "c.cpp"
            exe = pathlib.Path(tmp) / "c"
            src.write_text(HARNESS.replace("BODY", body))
            build = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                                    "-fsanitize=address,undefined", str(src), "-o", str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            out = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("COUNT_OK", out.stdout)

    def test_replay_applies_the_count_before_split_and_event_and_frees_the_heap(self):
        body = function(DDI, "static __declspec(noinline) HRESULT ReplayDispatch(")
        record = body.index("OwnerIndirect(dispatch.indirect, &args, &count, &indirect);")
        apply = body.index("ApplyDispatchCount(owner, &indirect, &no_commands);")
        split = body.index("SplitBeforeTag(")
        dispatch = body.index("AgxD3d12OwnerDispatch(")
        self.assertLess(record, apply)
        self.assertLess(apply, split)
        self.assertLess(apply, dispatch)
        if "AdmissionUmdEtwDispatch(" in body:
            self.assertLess(apply, body.index("AdmissionUmdEtwDispatch("))
        early = body[apply:split]
        self.assertIn("if (FAILED(count_hr) || no_commands) {", early)
        self.assertIn("if (heap) HeapFree(GetProcessHeap(), 0, heap);", early)
        self.assertIn("return count_hr;", early)

    def test_owner_still_refuses_a_count_buffer_it_never_receives(self):
        # the owner keeps its contract (no count buffer); ReplayDispatch resolves the count first
        owner = OWNER[OWNER.index('extern "C" HRESULT AgxD3d12OwnerDispatch('):]
        owner = owner[:owner.index('\n}\n')]
        self.assertIn("indirect->CountBuffer ||", owner)
        self.assertIn("for (unsigned i = 0; i < indirect->MaxCount", owner)


if __name__ == "__main__":
    unittest.main()
