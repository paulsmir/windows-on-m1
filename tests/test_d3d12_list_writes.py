"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

WriteBufferImmediate and ResolveSubresourceRegion were rejected (a list error
ends the application's recording), OfferResources and ReclaimResources removed
the device. Runs the driver's own recorders against stubs: each immediate
value becomes one aligned 32-bit clear at its own heap offset; a resolve keeps
its rectangle and never leaves either level; a decompression in place records
nothing; a reclaim says that the content is still there.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import plane_formats

DDI = (Path(__file__).resolve().parents[1] / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()


def cut(start, end):
    begin = DDI.index(start)
    return DDI[begin:DDI.index(end, begin)]


PROGRAM = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
#define VOID void
#define APIENTRY
#define E_INVALIDARG -1
#define S_OK 0
#define FALSE 0
typedef unsigned UINT, UINT32; typedef int HRESULT, BOOL; typedef uint64_t UINT64; typedef int DXGI_FORMAT;
enum { kDescriptorUavBuffer = 5, kCommandClearUav = 8, kCommandTextureRegionCopy = 7, kCommandResolve = 12, kListCommands = 6 };
enum { D3D12DDI_RT_BUFFER = 1, D3D12DDI_RT_TEXTURE2D = 3 };
enum D3D12DDI_RESOLVE_MODE { D3D12DDI_RESOLVE_MODE_DECOMPRESS, D3D12DDI_RESOLVE_MODE_MIN, D3D12DDI_RESOLVE_MODE_MAX, D3D12DDI_RESOLVE_MODE_AVERAGE, D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073 };
struct D3D12DDI_RECT { long left, top, right, bottom; };
struct D3D12DDI_HDEVICE { void *pDrvPrivate; }; struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
struct D3D12DDI_HRESOURCE { void *pDrvPrivate; };
struct D3D12DDI_HANDLE_AND_TYPE { void *Handle; int Type; };
struct D3D12DDIARG_OFFERRESOURCES { UINT NumObjects; const D3D12DDI_HANDLE_AND_TYPE *pObjects; };
struct D3D12DDIARG_RECLAIMRESOURCES_0001 { UINT NumObjects; const D3D12DDI_HANDLE_AND_TYPE *pObjects; BOOL *pDiscarded; UINT WaitMask; };
struct D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 { UINT64 Dst; UINT32 Value; };
enum D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 { D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_DEFAULT, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT };
struct AgxD3d12Heap { UINT64 gpuva, bytes; bool native; };
struct AgxD3d12Device { AgxD3d12Heap *heap; };
struct AgxD3d12Resource { AgxD3d12Heap *heap; int type; UINT width, height, levels, layers; DXGI_FORMAT format; };
PLANES
struct AgxD3d12Descriptor { UINT kind; AgxD3d12Heap *heap; UINT64 offset, bytes; };
struct AgxD3d12ClearUav { AgxD3d12Descriptor view; UINT values[4], is_float, marker_out, rects; };
struct AgxD3d12Resolve { AgxD3d12Heap *dst, *src; UINT dst_level, dst_layer, src_layer, dst_plane, src_plane; D3D12DDI_RESOLVE_MODE mode; DXGI_FORMAT format; UINT dst_x, dst_y, src_x, src_y, width, height; };
struct AgxD3d12TextureRegionCopy { AgxD3d12Heap *dst, *src; UINT dst_level, dst_layer, dst_x, dst_y, src_level, src_layer, src_x, src_y, width, height, layers, planar, dst_plane, src_plane; };
struct AgxD3d12Command { UINT kind, unpredicated; AgxD3d12ClearUav clear_uav; AgxD3d12Resolve resolve; AgxD3d12TextureRegionCopy region_copy; };
struct AgxD3d12CommandList { AgxD3d12Device *device; UINT closed, commands, immediates, immediates_out; AgxD3d12Command command[8]; };
static UINT errors;
static void ListError(AgxD3d12CommandList *, HRESULT) { ++errors; }
static UINT told[3];
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *v, UINT n) { if (n == 3) memcpy(told, v, 12); }
static void ResidencyReceipt(const char *, UINT, const D3D12DDI_HANDLE_AND_TYPE *) {}
static AgxD3d12Command *AppendCommand(AgxD3d12CommandList *l) {
  AgxD3d12Command *c = &l->command[l->commands++]; memset(c, 0, sizeof(*c)); return c; }
static AgxD3d12Heap *HeapAt(AgxD3d12Device *d, UINT64 va, UINT64 *offset) {
  if (va < d->heap->gpuva || va >= d->heap->gpuva + d->heap->bytes) return nullptr;
  *offset = va - d->heap->gpuva; return d->heap; }
OFFER
CLOSE
LISTS
int main() {
  BOOL lost[2] = {7, 7}; D3D12DDIARG_RECLAIMRESOURCES_0001 r = {2, nullptr, lost, 9}; D3D12DDIARG_OFFERRESOURCES o = {2, nullptr};
  assert(OfferResources({}, &o) == S_OK && ReclaimResources({}, &r) == S_OK && !lost[0] && !lost[1] && !r.WaitMask);
  AgxD3d12Heap heap = {0x10000, 0x100, true}, target = {0x20000, 0x100, true}; AgxD3d12Device device = {&heap};
  static AgxD3d12CommandList list; list.device = &device; D3D12DDI_HCOMMANDLIST h = {&list};
  D3D12DDI_WRITEBUFFERIMMEDIATE_PARAMETER_0032 w[2] = {{0x10004, 11}, {0x100fc, 22}};
  D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_0032 modes[2] = {D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN, D3D12DDI_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT};
  WriteBufferImmediate(h, 2, w, modes);
  assert(!list.command[0].clear_uav.marker_out && list.command[1].clear_uav.marker_out);
  CloseCommandList(h); assert(list.closed && told[0] == 0 && told[1] == 2 && told[2] == 1);
  assert(!errors && list.commands == 2);
  for (UINT i = 0; i < 2; ++i) {
    const AgxD3d12Command &c = list.command[i];
    assert(c.kind == kCommandClearUav && c.clear_uav.view.kind == kDescriptorUavBuffer && c.clear_uav.view.bytes == 4 &&
           c.clear_uav.view.offset == w[i].Dst - 0x10000 && c.clear_uav.values[0] == w[i].Value && !c.clear_uav.is_float);
  }
  w[0].Dst = 0x10002; WriteBufferImmediate(h, 1, w, nullptr); assert(errors == 1 && list.commands == 2);
  w[0].Dst = 0x10100; WriteBufferImmediate(h, 1, w, nullptr); assert(errors == 2 && list.commands == 2);
  AgxD3d12Resource s = {&heap, D3D12DDI_RT_TEXTURE2D, 64, 32, 1, 2}, d = {&target, D3D12DDI_RT_TEXTURE2D, 128, 64, 2, 1};
  D3D12DDI_HRESOURCE hs = {&s}, hd = {&d}; D3D12DDI_RECT rect = {8, 4, 24, 20};
  ResolveSubresourceRegion(h, hd, 1, 40, 10, hs, 1, &rect, 28, D3D12DDI_RESOLVE_MODE_AVERAGE);
  const AgxD3d12Resolve &v = list.command[2].resolve;
  assert(errors == 2 && list.commands == 3 && list.command[2].kind == kCommandResolve && v.dst_level == 1 && v.src_layer == 1 &&
         v.dst_x == 40 && v.dst_y == 10 && v.src_x == 8 && v.src_y == 4 && v.width == 16 && v.height == 16 && v.mode == D3D12DDI_RESOLVE_MODE_AVERAGE);
  ResolveSubresourceRegion(h, hd, 1, 49, 10, hs, 1, &rect, 28, D3D12DDI_RESOLVE_MODE_AVERAGE); /* 49 + 16 > 64 */
  assert(errors == 3 && list.commands == 3);
  ResolveSubresourceRegion(h, hd, 0, 0, 0, hs, 0, nullptr, 28, D3D12DDI_RESOLVE_MODE_ENCODE_SAMPLER_FEEDBACK_0073); assert(errors == 4);
  ResolveSubresourceRegion(h, hs, 1, 0, 0, hs, 1, nullptr, 28, D3D12DDI_RESOLVE_MODE_DECOMPRESS);
  assert(errors == 4 && list.commands == 3);
  ResolveSubresourceRegion(h, hd, 0, 1, 2, hs, 1, nullptr, 28, D3D12DDI_RESOLVE_MODE_DECOMPRESS);
  for (UINT i = 0; i < list.commands; ++i) assert(list.command[i].unpredicated); /* none is on D3D12's list of predicated calls */
  const AgxD3d12TextureRegionCopy &c = list.command[3].region_copy;
  assert(errors == 4 && list.command[3].kind == kCommandTextureRegionCopy && c.dst_x == 1 && c.dst_y == 2 && c.width == 64 && c.height == 32 && c.layers == 1 && !c.planar);
  /* D24S8 (45), 2 mips x 2 slices: subresource 7 is the stencil of mip 1 slice 1; averaged, or past the planes: refused */
  AgxD3d12Resource z = {&heap, D3D12DDI_RT_TEXTURE2D, 64, 32, 2, 2, 45}; D3D12DDI_HRESOURCE hz = {&z};
  ResolveSubresourceRegion(h, hz, 5, 0, 0, hz, 7, nullptr, 45, D3D12DDI_RESOLVE_MODE_DECOMPRESS);
  const AgxD3d12TextureRegionCopy &p = list.command[4].region_copy;
  assert(errors == 4 && list.commands == 5 && p.planar && p.dst_plane == 1 && p.src_plane == 1 && p.dst_level == 1 && p.src_level == 1 &&
         p.dst_layer == 0 && p.src_layer == 1 && p.width == 32 && p.height == 16);
  ResolveSubresourceRegion(h, hz, 5, 0, 0, hz, 7, nullptr, 45, D3D12DDI_RESOLVE_MODE_AVERAGE); assert(errors == 5 && list.commands == 5);
  ResolveSubresourceRegion(h, hz, 5, 0, 0, hz, 8, nullptr, 45, D3D12DDI_RESOLVE_MODE_DECOMPRESS); assert(errors == 6 && list.commands == 5);
  /* ResolveSubresource takes either plane: subresource 5 is the stencil of mip 1 slice 0 */
  ResolveSubresource(h, hz, 5, hz, 6, 45);
  const AgxD3d12Resolve &w1 = list.command[5].resolve;
  assert(errors == 6 && list.commands == 6 && w1.dst_plane == 1 && w1.dst_level == 1 && w1.dst_layer == 0 && w1.src_plane == 1 && w1.src_layer == 1 && !w1.width && w1.mode == D3D12DDI_RESOLVE_MODE_AVERAGE);
  /* the smallest and largest sample, of a stencil too, in a rectangle */
  for (D3D12DDI_RESOLVE_MODE m : {D3D12DDI_RESOLVE_MODE_MIN, D3D12DDI_RESOLVE_MODE_MAX}) {
    list.commands = 5; ResolveSubresourceRegion(h, hz, 4, 2, 3, hz, 6, &rect, 45, m);
    const AgxD3d12Resolve &q = list.command[5].resolve;
    assert(errors == 6 && list.commands == 6 && q.mode == m && q.dst_plane == 1 && q.src_plane == 1 && q.src_layer == 1 && q.dst_x == 2 && q.dst_y == 3 && q.src_x == 8 && q.width == 16);
  }
  list.commands = 5; ResolveSubresource(h, hz, 8, hz, 0, 45); ResolveSubresource(h, hz, 0, hz, 8, 45); assert(errors == 8 && list.commands == 5);
  return 0;
}
'''


class ListWrites(unittest.TestCase):
    def test_recorders(self):
        source = PROGRAM.replace('\nPLANES\n', '\n' + plane_formats(DDI) + '\n', 1)
        source = source.replace('\nOFFER\n', '\n' + cut('static HRESULT APIENTRY OfferResources(', '/* C2a (D3D12-C plan'), 1)
        source = source.replace('\nLISTS\n', '\n' + cut('static VOID APIENTRY ResolveSubresource(',
                                             'static_assert(std::is_same_v<decltype(&ResolveSubresourceRegion)'), 1)
        source = source.replace('\nCLOSE\n', '\n' + cut('static VOID APIENTRY CloseCommandList(',
                                                          'static VOID APIENTRY ResetCommandList('), 1)
        with tempfile.TemporaryDirectory() as tmp:
            path, binary = Path(tmp) / 'case.cpp', Path(tmp) / 'case'
            path.write_text(source)
            built = subprocess.run([os.environ.get('CC', 'clang'), '-x', 'c++', '-std=c++17', '-Wno-everything',
                                    str(path), '-lc++', '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
            self.assertEqual(ran.returncode, 0, ran.stderr)


if __name__ == '__main__':
    unittest.main()
