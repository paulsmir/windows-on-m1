"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A list error makes the runtime remove the application's device. These calls are
valid D3D12, or name state no shader reads, and removed it:
a clear with more than 8 rectangles, a copy of an empty box or of no bytes, a
view of a released buffer, a draw whose render targets are all null, an indexed
draw without an index buffer (every index is 0), and with SM 5.0 bytecode a root signature with a
register or space the shader cannot name. The driver's own recorders run: every
rectangle is recorded once and in order, eight or fewer stay one command (the
render pass absorbs those), an empty copy records nothing, a released view is
unbound, and calls that are really wrong still report their error. A root UAV or
SRV is compiled without bounds checks: a call whose shader names an unbound one
runs the variant compiled with them, or its store would land in the driver's own
batch memory. The shader may never reach that access, so the call is not lost;
it is dropped, with its clears kept, only when that variant does not compile.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from tests import d3d12_heap_ranges_source as heap_ranges
from test_d3d12_view_mapping import block, plane_formats

ROOT = Path(__file__).resolve().parents[1]
DDI = (ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()

RECORD = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
#define APIENTRY
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_NOTIMPL (-2)
#define FAILED(x) ((x) < 0)
#define AGX_LIST_BIT(m) 1ull
typedef void VOID; typedef unsigned UINT; typedef int INT, HRESULT, BOOL; typedef uint64_t UINT64; typedef float FLOAT; typedef unsigned char UINT8;
typedef unsigned long SIZE_T;
struct RECT { long left, top, right, bottom; }; typedef RECT D3D12DDI_RECT;
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
struct D3D12DDI_CPU_DESCRIPTOR_HANDLE { SIZE_T ptr; };
struct D3D12DDI_VERTEX_BUFFER_VIEW { UINT64 BufferLocation; UINT SizeInBytes, StrideInBytes; };
struct D3D12DDI_INDEX_BUFFER_VIEW { UINT64 BufferLocation; UINT SizeInBytes, Format; };
struct D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW { UINT64 BufferLocation, SizeInBytes, BufferFilledSizeLocation; };
struct D3D12DDIARG_BUFFER_PLACEMENT {struct {struct {struct {void *pDrvPrivate;} hResource;UINT64 Offset;} UMD;} BaseAddress;};
enum { D3D12DDI_RT_BUFFER = 1, DXGI_FORMAT_R16_UINT = 57, DXGI_FORMAT_R32_UINT = 42 };
enum { kDescriptorRtv = 1, kDescriptorDsv = 2, kDescriptorUavBuffer = 5, kDescriptorUavTypedBuffer = 6, kDescriptorUavTexture = 7 };
enum { kCommandCopy = 1, kCommandClear = 3, kCommandDraw = 5, kCommandClearDepth = 6, kCommandClearUav = 8, kCommandDispatch = 9, kCommandIndirectExpand = 11,
       kCommandGsBind = 20, kCommandHsBind, kCommandDsBind, kListCommands = 40 };
enum { D3D12DDI_SHADER_VISIBILITY_VERTEX = 1, D3D12DDI_SHADER_VISIBILITY_HULL, D3D12DDI_SHADER_VISIBILITY_DOMAIN,
       D3D12DDI_SHADER_VISIBILITY_GEOMETRY, D3D12DDI_SHADER_VISIBILITY_PIXEL };
static constexpr UINT kDrawVertexBuffers = 16, kVertexBuffers = 32, kSoTargets = 4;
struct AgxD3d12Heap { UINT64 gpuva, bytes; bool native; };
struct AgxD3d12Resource { AgxD3d12Heap *heap; UINT type; UINT64 gpuva, bytes; };
struct AgxD3d12Descriptor { UINT kind; AgxD3d12Heap *heap; UINT id; };
struct AgxD3d12VertexBuffer { AgxD3d12Heap *heap; UINT64 offset; UINT stride, size; };
struct AgxD3d12SoTarget { AgxD3d12Heap *heap, *filled; UINT64 offset, size, filled_offset; };
struct AgxD3d12Indirect { AgxD3d12Heap *args, *count; UINT64 args_offset, count_offset; UINT stride, max_count, record_bytes; };
enum { DXBC_NIR_MEMORY_READ = 1, DXBC_NIR_MEMORY_WRITE = 2, AGX_D3D12_ZERO_INDICES_MAX = 1 << 24 };
enum { kUavSlots = 8, kSrvSlots = 128, DXBC_NIR_SRV_SSBO_SLOT = 16, DXBC_NIR_MAX_SRV_SSBOS = 16, kAnyStage = 0x7fffffff };
enum { AGX_D3D12_HEAP_VS, AGX_D3D12_HEAP_PS, AGX_D3D12_HEAP_GS, AGX_D3D12_HEAP_HS, AGX_D3D12_HEAP_DS, AGX_D3D12_HEAP_CS };
struct AGX_D3D12_UNCHECKED { uint32_t Cbvs, Buffers; }; struct AgxD3d12PipelineState; struct AgxD3d12RootSignature { UINT parameters; };
struct AgxD3d12Dispatch { AgxD3d12PipelineState *pso; UINT groups[3], checked; AgxD3d12Heap *uav_heap[kUavSlots], *srv_heap[kSrvSlots]; AgxD3d12Indirect indirect; }; struct D3D12DDI_VIEWPORT { float f[6]; };
struct AgxD3d12PipelineState { void *maps; UINT vs_dwords, hs_dwords, ds_dwords, gs_dwords, ps_tag, vb_packed, vb_slot[16]; struct { UINT declared; } so;
  UINT cs_dwords, cs_tag; struct { AGX_D3D12_UNCHECKED Unchecked; } compute; struct { AGX_D3D12_UNCHECKED Unchecked[5]; void *Vs; UINT VsMemoryAccess; } graphics; };
struct AgxD3d12Draw { AgxD3d12PipelineState *pso; AgxD3d12Dispatch vs_bind, ps_bind; UINT rtvs; AgxD3d12Descriptor rtv[8], dsv;
  D3D12DDI_VIEWPORT viewport; RECT scissor; void *viewport_set; UINT topology; AgxD3d12VertexBuffer vb[16]; FLOAT blend_factor[4];
  UINT stencil_ref, sample_count, sample_word, vertices, instances, start_vertex, start_instance; AgxD3d12Heap *index_heap; UINT64 index_offset;
  UINT index_size, index_bytes; INT base_vertex; AgxD3d12Indirect indirect; AgxD3d12SoTarget so[4]; };
TYPES
struct AgxD3d12Command { UINT kind, unpredicated; struct { AgxD3d12Heap *dst; UINT64 dst_offset; AgxD3d12Heap *src; UINT64 src_offset, bytes; } copy;
  AgxD3d12Clear clear; AgxD3d12ClearDepth clear_depth; AgxD3d12ClearUav clear_uav; AgxD3d12Draw draw; AgxD3d12Dispatch dispatch; struct { UINT state; AgxD3d12Indirect indirect; } indirect_expand; };
struct AgxD3d12SignatureArgument { UINT type; }; struct AgxD3d12CommandSignature { UINT kind, arguments, stride, record_bytes; AgxD3d12SignatureArgument argument[2]; };
struct AgxD3d12IndirectState { int list; AgxD3d12CommandSignature signature; }; struct D3D12DDI_HCOMMANDSIGNATURE { void *pDrvPrivate; };
#define E_OUTOFMEMORY (-3)
#define SUCCEEDED(x) ((x) >= 0)
#define ARRAYSIZE(a) (sizeof(a) / sizeof(*(a)))
static void *GetProcessHeap() { return nullptr; }
static AgxD3d12IndirectState states[4];
static void *HeapAlloc(void *, int, size_t) { return states; }
static void *HeapReAlloc(void *, int, void *, size_t) { return nullptr; }
struct AgxD3d12Device { AgxD3d12Heap *heap; };
struct AgxD3d12CommandList { AgxD3d12Device *device; UINT64 state; UINT commands; AgxD3d12PipelineState *pso;
  AgxD3d12RootSignature *compute_root; UINT64 compute_root_va[2]; UINT compute_root_dwords[2]; void *graphics_root; UINT64 graphics_root_va[2]; UINT graphics_root_dwords[2]; UINT rtvs; AgxD3d12Descriptor rtv[8], dsv;
  D3D12DDI_VIEWPORT viewport; RECT scissor; void *viewport_set; UINT topology; AgxD3d12VertexBuffer vb[16]; UINT vb_high_live;
  AgxD3d12SoTarget so[4]; FLOAT blend_factor[4]; UINT stencil_ref, sample_count, sample_word; AgxD3d12Heap *index_heap; UINT64 index_offset;
  UINT index_size, index_bytes; AgxD3d12VertexBuffer vb_high[16]; AgxD3d12Command command[64]; AgxD3d12IndirectState *indirect_states; UINT indirect_state_count, indirect_state_capacity; };
static void CopyListState(int *, const AgxD3d12CommandList *) {}
static AgxD3d12CommandList *ListOf(D3D12DDI_HCOMMANDLIST handle) { return static_cast<AgxD3d12CommandList *>(handle.pDrvPrivate); }
static UINT errors, compiled;
static void ListError(AgxD3d12CommandList *, HRESULT) { ++errors; }
static UINT unbound[8], unbounds; /* {stage, missing} of measure-d3d12-unbound-root */
static UINT dropped[6], drops; /* measure-d3d12-dropped-call, the name trace level 2 keeps */
typedef int LONG; static LONG InterlockedIncrement(volatile LONG *v) { return *v = *v + 1; }
static void AdmissionUmdDiagnostic(const char *name, HRESULT, const UINT *v, UINT n) {
  if (!strcmp(name, "measure-d3d12-dropped-call")) { assert(n == 6); memcpy(dropped, v, sizeof(dropped)); ++drops; }
  if (!strcmp(name, "measure-d3d12-unbound-root")) { unbound[0] = v[0]; unbound[1] = v[1]; ++unbounds; } }
static AgxD3d12Command *AppendCommand(AgxD3d12CommandList *l) {
  assert(l->commands < 64); AgxD3d12Command *c = &l->command[l->commands++]; memset(c, 0, sizeof(*c)); return c; }
static AgxD3d12Heap *HeapAt(AgxD3d12Device *d, UINT64 va, UINT64 *offset) {
  if (va < d->heap->gpuva || va >= d->heap->gpuva + d->heap->bytes) return nullptr;
  *offset = va - d->heap->gpuva; return d->heap; }
static bool CaptureViewportSet(AgxD3d12CommandList *) { return true; }
static HRESULT CompileForRecord(AgxD3d12Device *, AgxD3d12PipelineState *, const void *, bool) { ++compiled; return S_OK; }
static const decltype(AgxD3d12PipelineState::compute) &RecordCompute(const AgxD3d12PipelineState *p) { return p->compute; }
static const decltype(AgxD3d12PipelineState::graphics) &RecordGraphics(const AgxD3d12PipelineState *p) { return p->graphics; }
static UINT table[6]; enum { kUnboundTable = 12 };
static AgxD3d12Dispatch bound[6]; /* by shader visibility, 0 compute */
static UINT ResolveRoot(AgxD3d12CommandList *, const void *, UINT64 *, UINT *, UINT stage, AgxD3d12Dispatch *out) {
  const UINT s = stage == kAnyStage ? 0 : stage; memcpy(out->uav_heap, bound[s].uav_heap, sizeof(out->uav_heap)); memcpy(out->srv_heap, bound[s].srv_heap, sizeof(out->srv_heap)); return table[s]; }
FUNCTIONS
static AgxD3d12Heap heap = {0x10000, 0x1000, true};
static AgxD3d12Device device = {&heap};
static AgxD3d12CommandList list;
static const D3D12DDI_HCOMMANDLIST h = {&list};
static void reset() { memset(&list, 0, sizeof(list)); list.device = &device; errors = compiled = unbounds = drops = 0; memset(bound, 0, sizeof(bound)); memset(table, 0, sizeof(table)); }
/* every rectangle once and in order, no command over 8, state repeated */
template <class F> static void pieces(UINT rects, UINT kind, F clear) {
  UINT seen = 0;
  assert(!errors && list.commands == (rects ? (rects + 7) / 8 : 1));
  for (UINT c = 0; c < list.commands; ++c) {
    assert(list.command[c].kind == kind);
    const auto &r = clear(list.command[c]);
    assert(r.rects <= 8 && (r.rects == 8 || c + 1 == list.commands));
    for (UINT i = 0; i < r.rects; ++i, ++seen)
      assert(r.rect[i].left == long(seen) && r.rect[i].top == long(seen + 1) && r.rect[i].right == long(seen + 2) && r.rect[i].bottom == long(seen + 3));
  }
  assert(seen == rects);
}
int main() {
  AgxD3d12Descriptor rtv = {kDescriptorRtv, &heap, 7}, dsv = {kDescriptorDsv, &heap, 8}, uav = {kDescriptorUavTexture, &heap, 9},
                     raw = {kDescriptorUavBuffer, &heap, 10}, none = {};
  const auto at = [](AgxD3d12Descriptor &d) { return D3D12DDI_CPU_DESCRIPTOR_HANDLE{reinterpret_cast<SIZE_T>(&d)}; };
  std::vector<D3D12DDI_RECT> rect; for (long i = 0; i < 400; ++i) rect.push_back({i, i + 1, i + 2, i + 3});
  const FLOAT color[4] = {1, 2, 3, 4}; const UINT words[4] = {5, 6, 7, 8};
  for (UINT n : {0u, 1u, 8u, 9u, 16u, 17u, 320u}) {
    reset(); ClearRenderTargetView(h, at(rtv), color, n, n ? rect.data() : nullptr);
    pieces(n, kCommandClear, [&](AgxD3d12Command &c) -> AgxD3d12Clear & { assert(c.clear.rtv.id == 7 && c.clear.color[3] == 4); return c.clear; });
    reset(); ClearDepthStencilView(h, at(dsv), 3, 0.5f, 9, n, n ? rect.data() : nullptr);
    pieces(n, kCommandClearDepth, [&](AgxD3d12Command &c) -> AgxD3d12ClearDepth & {
      assert(c.clear_depth.dsv.id == 8 && c.clear_depth.flags == 3 && c.clear_depth.depth == 0.5f && c.clear_depth.stencil == 9); return c.clear_depth; });
    reset(); RecordClearUav(h, at(uav), words, 0, n, n ? rect.data() : nullptr);
    pieces(n, kCommandClearUav, [&](AgxD3d12Command &c) -> AgxD3d12ClearUav & {
      assert(c.clear_uav.view.id == 9 && c.clear_uav.values[3] == 8 && !c.clear_uav.is_float); return c.clear_uav; });
  }
  /* a clear that does not fit the list, or has a count without rectangles, records no part of itself */
  reset(); ClearRenderTargetView(h, at(rtv), color, 321, rect.data()); assert(errors == 1 && !list.commands);
  reset(); ClearDepthStencilView(h, at(dsv), 3, 0, 0, 321, rect.data()); assert(errors == 1 && !list.commands);
  reset(); RecordClearUav(h, at(uav), words, 0, 321, rect.data()); assert(errors == 1 && !list.commands);
  reset(); ClearRenderTargetView(h, at(rtv), color, 0xffffffffu, rect.data()); assert(errors == 1 && !list.commands);
  reset(); ClearRenderTargetView(h, at(rtv), color, 9, nullptr); assert(errors == 1 && !list.commands);
  reset(); RecordClearUav(h, at(raw), words, 1, 0, nullptr); assert(errors == 1 && !list.commands);
  /* no plane named: nothing to clear */
  reset(); ClearDepthStencilView(h, at(dsv), 0, 0, 0, 0, nullptr); assert(!errors && !list.commands);
  /* copies: no bytes is no copy, a range outside the buffer stays an error */
  AgxD3d12Resource buffer = {&heap, D3D12DDI_RT_BUFFER, 0x10000, 0x1000};
  D3D12DDIARG_BUFFER_PLACEMENT place = {}; place.BaseAddress.UMD.hResource.pDrvPrivate = &buffer;
  reset(); CopyBufferRegion(h, place, place, 0); assert(!errors && !list.commands);
  reset(); CopyBufferRegion(h, place, place, 16); assert(!errors && list.commands == 1 && list.command[0].copy.bytes == 16 && !list.command[0].unpredicated);
  /* the atomic form is the same copy, which predication does not stop; no copy marks nothing */
  AtomicCopyBufferRegion(h, place, place, 8); assert(!errors && list.commands == 2 && list.command[1].copy.bytes == 8 && list.command[1].unpredicated && !list.command[0].unpredicated);
  AtomicCopyBufferRegion(h, place, place, 0); assert(!errors && list.commands == 2);
  reset(); CopyBufferRegion(h, place, place, 0x1001); assert(errors == 1 && !list.commands);
  /* views of released memory are unbound; the neighbours stay */
  reset();
  const D3D12DDI_VERTEX_BUFFER_VIEW vb[3] = {{0x10010, 64, 16}, {0x90000, 64, 16}, {0x10020, 32, 8}};
  IASetVertexBuffers(h, 0, 3, vb);
  assert(!errors && list.vb[0].heap == &heap && list.vb[0].offset == 0x10 && !list.vb[1].heap && !list.vb[1].stride && !list.vb[1].size &&
         list.vb[2].heap == &heap && list.vb[2].size == 32);
  const D3D12DDI_INDEX_BUFFER_VIEW ib = {0x10040, 12, DXGI_FORMAT_R32_UINT}, gone = {0x90000, 12, DXGI_FORMAT_R16_UINT}, odd = {0x10040, 12, 3};
  IASetIndexBuffer(h, &ib); assert(!errors && list.index_heap == &heap && list.index_size == 4 && list.index_bytes == 12 && list.index_offset == 0x40);
  IASetIndexBuffer(h, &gone); assert(!errors && !list.index_heap && !list.index_size && !list.index_bytes && !list.index_offset);
  IASetIndexBuffer(h, &odd); assert(errors == 1 && !list.index_heap);
  reset();
  const D3D12DDI_STREAM_OUTPUT_BUFFER_VIEW so[3] = {{0x10000, 64, 0x10100}, {0x90000, 64, 0x10100}, {0x10000, 64, 0x90000}};
  SoSetTargets(h, 0, 3, so);
  assert(!errors && list.so[0].heap == &heap && list.so[0].filled == &heap && !list.so[1].heap && !list.so[1].filled && !list.so[2].heap && !list.so[2].filled);
  /* draws */
  AgxD3d12PipelineState pso = {}; pso.vs_dwords = 1;
  const auto draw = [&](bool indexed) { RecordDraw(&list, 3, 1, 0, 0, 0, indexed); };
  reset(); list.pso = &pso; list.topology = 4; list.rtvs = 2; list.rtv[1] = none;
  draw(false); assert(!errors && list.commands == 1 && !list.command[0].draw.rtvs); /* all null: like no target */
  reset(); list.pso = &pso; list.topology = 4; list.rtvs = 2; list.rtv[1] = rtv;
  draw(false); assert(!errors && list.commands == 1 && list.command[0].draw.rtvs == 2 && list.command[0].draw.rtv[1].id == 7 && !list.command[0].draw.rtv[0].heap);
  reset(); list.pso = &pso; list.topology = 4; list.rtvs = 1; list.dsv = dsv;
  draw(false); assert(!errors && list.commands == 1 && list.command[0].draw.rtvs == 1); /* as before: the depth buffer is the size */
  reset(); list.pso = &pso; list.topology = 4; list.rtvs = 1; list.rtv[0] = rtv;
  pso.graphics.Vs = &pso;
  /* no index buffer: every index is 0. Lines and triangles cover nothing and are dropped unless another stage sees the vertices */
  for (UINT t : {2u, 3u, 4u, 5u, 10u, 11u, 12u, 13u}) for (UINT access : {0u, 1u, 2u}) {
    reset(); list.pso = &pso; list.topology = t; pso.graphics.VsMemoryAccess = access; draw(true);
    assert(!errors && compiled == 1 && list.commands == (access == 2 ? 1 : 0));
    assert(drops == (access == 2 ? 0 : 1) && (access == 2 || (!dropped[0] && dropped[1] == 6 && dropped[2] == 3 && dropped[3] == 1)));
  }
  pso.graphics.VsMemoryAccess = 0;
  const auto zeros = [&](UINT commands) { /* the last command draws 9 zero indices with the base vertex */
    RecordDraw(&list, 9, 2, 6, -7, 5, true); assert(!errors && list.commands == commands);
    const AgxD3d12Draw &d = list.command[commands - 1].draw;
    assert(!d.index_heap && d.index_size == 2 && !d.start_vertex && d.vertices == 9 && d.instances == 2 && d.base_vertex == -7 && d.start_instance == 5); };
  reset(); list.pso = &pso; list.topology = 1; zeros(1); /* points */
  RecordDraw(&list, 1u << 24, 1, 0, 0, 0, true); assert(!errors && list.commands == 2);
  RecordDraw(&list, (1u << 24) + 1, 1, 0, 0, 0, true); assert(!errors && list.commands == 2); /* more zeros than the owner keeps */
  pso.gs_dwords = 1; reset(); list.pso = &pso; list.topology = 4; zeros(2); pso.gs_dwords = 0;
  pso.hs_dwords = pso.ds_dwords = 1; reset(); list.pso = &pso; list.topology = 35; zeros(3); pso.hs_dwords = pso.ds_dwords = 0;
  pso.so.declared = 1; reset(); list.pso = &pso; list.topology = 4; zeros(1); pso.so.declared = 0;
  pso.graphics.Vs = nullptr; reset(); list.pso = &pso; list.topology = 4; zeros(1); pso.graphics.Vs = &pso; /* unknown: draws */
  /* indirect: the count is in GPU memory, so a draw that needs zero indices expands on the CPU */
  AgxD3d12Resource args = {&heap, D3D12DDI_RT_BUFFER, 0x10000, 0x1000}; AgxD3d12CommandSignature sig = {2, 1, 20, 20, {}};
  D3D12DDIARG_BUFFER_PLACEMENT from = {}; from.BaseAddress.UMD.hResource.pDrvPrivate = &args;
  const auto indirect = [&](UINT topology, UINT kind, bool index) { reset(); list.pso = &pso; list.topology = topology; sig.kind = kind;
    if (index) list.index_heap = &heap;
    ExecuteIndirect(h, {&sig}, 3, from, {}); assert(!errors); return list.commands ? list.command[0].kind : 0u; };
  assert(indirect(1, 2, false) == kCommandIndirectExpand && list.command[0].indirect_expand.indirect.max_count == 3 && list.indirect_state_count == 1);
  assert(indirect(4, 2, false) == 0 && indirect(4, 2, true) == kCommandDraw && indirect(1, 2, true) == kCommandDraw && indirect(1, 1, false) == kCommandDraw);
  assert(!list.indirect_state_count); pso.graphics.VsMemoryAccess = 2; assert(indirect(4, 2, false) == kCommandIndirectExpand); pso.graphics.VsMemoryAccess = 0;
  reset(); list.pso = &pso; list.topology = 4; list.rtvs = 1; list.rtv[0] = rtv;
  IASetIndexBuffer(h, &ib); draw(true); assert(!errors && list.commands == 1 && list.command[0].draw.index_heap == &heap);
  reset(); list.topology = 4; draw(false); assert(errors == 1 && !list.commands); /* no pipeline */
  reset(); list.topology = 4; draw(true); assert(errors == 1 && !list.commands);
  reset(); list.pso = &pso; list.topology = 33; draw(false); assert(errors == 1 && !list.commands); /* patches without a hull shader */
  /* root UAVs and SRVs without bounds checks: every slot the shader accesses must be bound */
  static AgxD3d12Heap released = {0x90000, 0x1000, false}; AgxD3d12RootSignature root = {1};
  AgxD3d12PipelineState cs = {}; cs.cs_dwords = 1;
  const auto dispatch = [&](UINT uav, AgxD3d12Heap *u, UINT srv, AgxD3d12Heap *s) {
    reset(); list.pso = &cs; list.compute_root = &root; if (uav < 8) bound[0].uav_heap[uav] = u; if (srv < 128) bound[0].srv_heap[srv] = s;
    RecordDispatch(&list, 2, 3, 4, nullptr); assert(!errors); return list.commands; };
  assert(dispatch(~0u, nullptr, ~0u, nullptr) == 1 && !unbounds); /* checked (table) slots may stay unbound */
  const auto checked = [&](UINT uav, AgxD3d12Heap *u, UINT srv, AgxD3d12Heap *s) {
    assert(dispatch(uav, u, srv, s) == 1); return list.command[0].dispatch.checked != 0; };
  assert(!checked(~0u, nullptr, ~0u, nullptr));
  for (UINT u : {0u, 5u, 7u}) {
    cs.compute.Unchecked = {0, 1u << u};
    assert(checked(~0u, nullptr, ~0u, nullptr) && unbounds == 1 && unbound[0] == AGX_D3D12_HEAP_CS && unbound[1] == 1u << u);
    assert(checked(u, &released, ~0u, nullptr) && checked(u ^ 1u, &heap, u, &heap));
    assert(!checked(u, &heap, ~0u, nullptr) && !unbounds && list.command[0].dispatch.pso == &cs);
  }
  for (UINT s : {0u, 9u, 15u}) {
    cs.compute.Unchecked = {0, 1u << (16 + s)};
    assert(checked(s & 7u, &heap, ~0u, nullptr) && unbound[1] == 1u << (16 + s) && checked(~0u, nullptr, s, &released));
    assert(!checked(~0u, nullptr, s, &heap) && !unbounds);
  }
  /* a bindless table that is not there drops the call; every other reason stays an error */
  cs.compute.Unchecked = {};
  for (UINT reason : {5u, 6u, 12u}) {
    reset(); list.pso = &cs; list.compute_root = &root; table[0] = reason; RecordDispatch(&list, 1, 1, 1, nullptr);
    assert(!list.commands && errors == (reason == kUnboundTable ? 0u : 1u));
    assert(drops == (reason == kUnboundTable ? 1u : 0u) && (!drops || (dropped[0] == 1 && dropped[1] == 12)));
  }
  cs.compute.Unchecked = {0xffffffffu, 0}; assert(!checked(~0u, nullptr, ~0u, nullptr)); /* constant buffers read zeros */
  AgxD3d12PipelineState full = {}; full.vs_dwords = full.gs_dwords = full.hs_dwords = full.ds_dwords = 1;
  const UINT visibility[5] = {D3D12DDI_SHADER_VISIBILITY_VERTEX, D3D12DDI_SHADER_VISIBILITY_PIXEL, D3D12DDI_SHADER_VISIBILITY_GEOMETRY,
                              D3D12DDI_SHADER_VISIBILITY_HULL, D3D12DDI_SHADER_VISIBILITY_DOMAIN};
  const auto patches = [&] { list.pso = &full; list.topology = 35; draw(false); assert(!errors); return list.commands; };
  reset(); assert(patches() == 4 && !unbounds && !list.command[3].draw.vs_bind.checked);
  for (UINT s = 0; s < 5; ++s) {
    memset(&full.graphics, 0, sizeof(full.graphics)); full.graphics.Unchecked[s].Buffers = 2;
    reset(); assert(patches() == 4 && unbounds == 1 && unbound[0] == s && unbound[1] == 2 && list.command[3].draw.vs_bind.checked);
    reset(); bound[visibility[s]].uav_heap[1] = &heap; assert(patches() == 4 && !unbounds && !list.command[3].draw.vs_bind.checked);
    for (UINT reason : {5u, 6u, 12u}) {
      reset(); table[visibility[s]] = reason; list.pso = &full; list.topology = 35; draw(false);
      assert(!list.commands && errors == (reason == kUnboundTable ? 0u : 1u));
      assert(drops == (reason == kUnboundTable ? 1u : 0u) && (!drops || (!dropped[0] && dropped[1] == 12)));
    }
  }
  /* a call dropped in every frame does not flood the trace */
  reset(); table[0] = kUnboundTable; list.pso = &cs; list.compute_root = &root;
  for (UINT i = 0; i < 2000; ++i) RecordDispatch(&list, 1, 1, 1, nullptr);
  assert(drops > 200 && drops < 270);
  reset(); cs.compute.Unchecked = {0, 1};
  UINT lines = 0; for (UINT i = 0; i < 2000; ++i) { assert(checked(~0u, nullptr, ~0u, nullptr)); lines += unbounds; }
  assert(lines > 200 && lines < 270);
}
'''
TYPES = ['static constexpr UINT kClearRects = 8;', 'struct AgxD3d12Clear {', 'struct AgxD3d12ClearDepth {', 'struct AgxD3d12ClearUav {']
FUNCTIONS = ['static UINT ClearPieces(', 'static AgxD3d12VertexBuffer &SetVertexSlot(', 'static AgxD3d12VertexBuffer VertexSlot(',
             'static UINT DrawTargets(', 'static bool ReceiptDue(', 'static void DroppedCall(', 'static bool UnboundRoot(', 'static void RecordDispatch(', 'static VOID APIENTRY CopyBufferRegion(', 'static VOID APIENTRY AtomicCopyBufferRegion(', 'static VOID APIENTRY ClearRenderTargetView(',
             'static VOID APIENTRY ClearDepthStencilView(', 'static void RecordClearUav(', 'static VOID APIENTRY IASetVertexBuffers(',
             'static VOID APIENTRY SoSetTargets(', 'static VOID APIENTRY IASetIndexBuffer(', 'static bool DegenerateDraw(', 'static void RecordDraw(', 'static VOID APIENTRY ExecuteIndirect(']

COPY_MAIN = r'''
int main() {
 AgxD3d12Heap th={reinterpret_cast<void *>(1),0x10000,131072},bh={reinterpret_cast<void *>(2),0x30000,65536};
 AgxD3d12Resource b={&bh,0x30000,65536,D3D12DDI_RT_BUFFER,0,65536,1,1,1};
 D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT fp={42,4,4,4,256,1024};
 D3D12DDIARG_PLACED_RESOURCE tl={D3D12DDI_RL_SELECT_SUBRESOURCE,nullptr},bl={D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED,&fp};
 D3D12DDIARG_BUFFER_PLACEMENT tex={},buf={};buf.BaseAddress.UMD.hResource.pDrvPrivate=&b;
 AgxD3d12CommandList l={};D3D12DDI_HCOMMANDLIST h={&l};
 const D3D12DDI_BOX empty[]={{2,0,0,2,1,1},{3,0,0,2,1,1},{0,1,0,1,1,1},{0,1,0,1,0,1},{0,0,1,1,1,1},{0,0,1,1,1,0}};
 for(UINT type:{D3D12DDI_RT_TEXTURE1D,D3D12DDI_RT_TEXTURE2D,D3D12DDI_RT_TEXTURE3D}) {
  AgxD3d12Resource t={&th,0x10000,131072,type,42,4,type==D3D12DDI_RT_TEXTURE1D?1u:4u,type==D3D12DDI_RT_TEXTURE3D?4u:1u,1};
  tex.BaseAddress.UMD.hResource.pDrvPrivate=&t;
  for(const auto &box:empty) {
   l={};CopyTextureRegion(h,&tex,tl,0,0,0,&tex,tl,&box);assert(!l.error&&!l.commands);
   l={};CopyTextureRegion(h,&tex,tl,0,0,0,&buf,bl,&box);assert(!l.error&&!l.commands);
   l={};CopyTextureRegion(h,&buf,bl,0,0,0,&tex,tl,&box);assert(!l.error&&!l.commands);
  }
  const D3D12DDI_BOX one={1,0,0,2,1,1};
  l={};CopyTextureRegion(h,&tex,tl,0,0,0,&tex,tl,&one);
  assert(!l.error&&l.commands==1&&l.recorded.region_copy.src_x==1&&l.recorded.region_copy.width==1&&l.recorded.region_copy.height==1);
 }
}
'''

COPY_MAIN = '#include <initializer_list>' + COPY_MAIN
BIND_STUB = 'static UINT BindTable(AgxD3d12CommandList *,const AgxD3d12RootSignature *,const AgxD3d12RootParameter &,UINT64,AgxD3d12Dispatch *) {return 0;}'
IDENTITY_MAIN = r'''
int main() {
 /* SM 5.0 names b0..b13, t0..t127, u0..u7 and s0..s15 of space 0 and nothing else */
 FakePso pso={}; AgxD3d12CommandList list={nullptr,&pso}; AgxD3d12RootSignature root={};
 UINT64 va[64]={1,2,3}; UINT words[64]={}; AgxD3d12Dispatch out={};
 BYTE memory[64*8]={}; heaps[0]={memory,sizeof(memory),0};heaps[1]=heaps[0];heaps[2]=heaps[0];
 const auto run=[&](){out=AgxD3d12Dispatch{};return ResolveRoot(&list,&root,va,words,kAnyStage,&out);};
 root.parameters=3; const UINT V=D3D12DDI_SHADER_VISIBILITY_ALL;
 const struct {UINT type,limit;} views[]={{D3D12DDI_ROOT_PARAMETER_TYPE_CBV,14},{D3D12DDI_ROOT_PARAMETER_TYPE_SRV,128},{D3D12DDI_ROOT_PARAMETER_TYPE_UAV,8}};
 for(const auto &v:views) {
  const auto at=[&](UINT s){return v.type==D3D12DDI_ROOT_PARAMETER_TYPE_CBV?out.cb_heap[s]:v.type==D3D12DDI_ROOT_PARAMETER_TYPE_SRV?out.srv_heap[s]:out.uav_heap[s];};
  root.parameter[0]={v.type,0,1,0,2,V,0,0};           /* another space must not land on register 0 */
  root.parameter[1]={v.type,v.limit,0,2,2,V,0,0};
  root.parameter[2]={v.type,v.limit-1,0,4,2,V,0,0};   /* the last nameable one still binds */
  assert(!run() && !at(0) && at(v.limit-1)==&heaps[2]);
  va[2]=9; assert(!run() && !at(v.limit-1)); va[2]=3; /* released memory reads as unbound */
 }
 root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,0,1,0,2,V,0,0};
 root.parameter[1]={D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,14,0,2,2,V,0,0};
 root.parameter[2]={D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,13,0,4,2,V,0,0}; words[5]=77;
 assert(!run() && !out.cb_constants[0] && out.cb_constants[13]==5 && out.cb_count[13]==2 && out.root_dwords[5]==77);
 root.parameter[2].dwords=61; assert(run()==5); /* beyond the 64 root words */
 /* tables */
 root.parameters=1; root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,V,0,2};
 AgxD3d12Range *r=RangesOf(&root); const auto d=[&](UINT i){return reinterpret_cast<const AgxD3d12Descriptor*>(memory+64*i);};
 r[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,2,0,1,0}; r[1]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,2,4,0,2};
 assert(!run() && !out.srv_descriptor[0] && out.srv_descriptor[4]==d(2) && out.srv_descriptor[5]==d(3));
 r[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV,1,8,0,0}; assert(!run() && out.srv_descriptor[4]==d(2));
 r[1]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,4,4,0,6};  /* its last two entries are past the heap */
 assert(!run() && out.srv_descriptor[4]==d(6) && out.srv_descriptor[5]==d(7) && !out.srv_descriptor[6] && !out.srv_descriptor[7]);
 r[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,1,16,0,0}; r[1]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,2,3,0,15};
 assert(!run() && out.sampler[3]==reinterpret_cast<const AgxD3d12SamplerDescriptor*>(memory+480) && !out.sampler[4]);
 va[0]=9; assert(!run() && !out.sampler[3]); va[0]=1;
 r[0]={9,1,0,0,0}; assert(run()==4); /* no such range type */
 root.parameters=0; root.static_samplers=1;
 StaticSamplersOf(&root)[0]={V,1,0}; assert(!run() && !out.static_sampler[0]);
 StaticSamplersOf(&root)[0]={V,0,16}; assert(!run());
 StaticSamplersOf(&root)[0]={V,0,15}; assert(!run() && out.static_sampler[15]);
}
'''


# The replay's choice of a pipeline, cut out of ReplayDispatch and ReplayDraw.
REPLAY = r'''
#include <cassert>
#include <cstring>
#include <initializer_list>
#define S_OK 0
typedef unsigned UINT; typedef int HRESULT;
enum { AGX_D3D12_HEAP_VS, AGX_D3D12_HEAP_PS, AGX_D3D12_HEAP_GS, AGX_D3D12_HEAP_HS, AGX_D3D12_HEAP_DS, AGX_D3D12_HEAP_CS, AGX_D3D12_HEAP_STAGES };
enum { kSamplerSlots = 16 };
KEY
struct AGX_D3D12_OWNER {}; struct AGX_D3D12_COMPUTE { int id; }; struct AGX_D3D12_GRAPHICS { int id; };
struct AgxD3d12PipelineState { AGX_D3D12_COMPUTE compute; AGX_D3D12_GRAPHICS graphics; };
struct AgxD3d12Dispatch { AgxD3d12PipelineState *pso; UINT checked; }; struct Bind { bool minmax; };
struct AgxD3d12HeapScratch {}; static AgxD3d12HeapScratch scratch_heap; static UINT freed, unset, cleared, asked; static bool compiles;
static void *GetProcessHeap() { return nullptr; }
static void HeapFree(void *, int, void *p) { assert(p == &scratch_heap); ++freed; }
static bool SlotMinmax(const Bind &b, unsigned char *slot) { slot[0] = b.minmax ? 2 : 0; return b.minmax; }
static AGX_D3D12_COMPUTE cs_variant; static AGX_D3D12_GRAPHICS gs_variant; static AgxD3d12MinmaxKey last;
static void *MinmaxVariant(AGX_D3D12_OWNER *, AgxD3d12PipelineState *, const AgxD3d12MinmaxKey &key, bool compute) {
  ++asked; last = key; return !compiles ? nullptr : compute ? static_cast<void *>(&cs_variant) : static_cast<void *>(&gs_variant); }
static HRESULT AgxD3d12OwnerSetHeap(AGX_D3D12_OWNER *, unsigned stage, void *binding) { assert(!binding); unset |= 1u << stage; return S_OK; }
struct AGX_D3D12_DRAW { AGX_D3D12_GRAPHICS *Pipeline; };
static HRESULT AgxD3d12OwnerDrawWithClears(AGX_D3D12_OWNER *, const AGX_D3D12_DRAW *draw, const int *clears, unsigned count, unsigned *, unsigned *) {
  assert(!draw && clears && count == 3); ++cleared; return -7; }
/* 1: runs *used; else the returned HRESULT */
static HRESULT replay_dispatch(AgxD3d12PipelineState *pso, UINT checked, bool minmax, bool slot, const AGX_D3D12_COMPUTE **used) {
  AGX_D3D12_OWNER o, *owner = &o; const AgxD3d12Dispatch dispatch = {pso, checked}; const Bind bind = {slot}; AgxD3d12HeapScratch *heap = &scratch_heap;
DISPATCH
  *used = pipeline; (void)heap; return 1;
}
static HRESULT replay_draw(AgxD3d12PipelineState *pso, UINT checked, bool minmax, bool slot, UINT clear_count, const AGX_D3D12_GRAPHICS **used) {
  AGX_D3D12_OWNER o, *owner = &o; const struct { AgxD3d12PipelineState *pso; AgxD3d12Dispatch vs_bind; } d = {pso, {nullptr, checked}};
  const Bind vs_bind = {false}, ps_bind = {slot}; const struct { const void *gs, *hs, *ds; } optional = {};
  struct { Bind gs_bind, hs_bind, ds_bind; int clears[3]; } s = {}, *scratch = &s; AGX_D3D12_DRAW draw = {&pso->graphics};
DRAW
  *used = draw.Pipeline; return 1;
}
int main() {
  AgxD3d12PipelineState pso = {}; const AGX_D3D12_COMPUTE *c; const AGX_D3D12_GRAPHICS *g;
  for (int variant : {0, 1}) for (int slots : {0, 1}) for (int minmax : {0, 1}) {
    compiles = variant; freed = unset = cleared = asked = 0; const bool wants = slots || minmax;
    /* every root view bound: as before, and without a variant the plain pipeline */
    assert(replay_dispatch(&pso, 0, minmax, slots, &c) == 1 && c == (variant && wants ? &cs_variant : &pso.compute) && asked == wants);
    assert(replay_draw(&pso, 0, minmax, slots, 3, &g) == 1 && g == (variant && wants ? &gs_variant : &pso.graphics) && asked == 2u * wants);
    assert(!freed && !unset && !cleared && (!wants || !last.checked));
    /* an unset one: the checked variant or nothing, never the plain pipeline; no error, the clears run */
    c = nullptr; g = nullptr;
    assert(replay_dispatch(&pso, 1, minmax, slots, &c) == variant && c == (variant ? &cs_variant : nullptr) && last.checked == 1);
    assert(last.heap == UINT(minmax) && last.slot[AGX_D3D12_HEAP_CS][0] == (slots ? 2 : 0));
    assert(freed == !variant && unset == (variant ? 0u : 1u << AGX_D3D12_HEAP_CS)); unset = 0;
    assert(replay_draw(&pso, 1, minmax, slots, 0, &g) == variant && g == (variant ? &gs_variant : nullptr) && !cleared && last.checked == 1);
    assert(unset == (variant ? 0u : (1u << AGX_D3D12_HEAP_CS) - 1u));
    assert(replay_draw(&pso, 1, minmax, slots, 3, &g) == (variant ? 1 : -7) && cleared == !variant); /* the clears' result */
  }
}
'''


class RefusedCalls(unittest.TestCase):
    def run_program(self, source, std='-std=c++17'):
        with tempfile.TemporaryDirectory(prefix='d3d12-refused-') as t:
            cpp, exe = Path(t) / 'a.cpp', Path(t) / 'a'
            cpp.write_text(source)
            built = subprocess.run(['clang++', std, '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(ROOT / 'drivers/apple-agx/mesa/dxbc'),
                                    str(cpp), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-4000:])
            ran = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr[-4000:])

    def test_recorders(self):
        types = '\n'.join(m if m.endswith(';') else block(DDI, m) + ';' for m in TYPES)
        functions = '\n'.join(block(DDI, m) for m in FUNCTIONS if m in DDI)
        self.run_program(RECORD.replace('TYPES', types, 1).replace('FUNCTIONS', functions, 1))

    def test_replay_never_runs_an_unchecked_shader_with_an_unset_root_view(self):
        def cut(signature, start, end):
            text = block(DDI, signature)
            return text[text.index(start):text.index(end)]
        dispatch = cut('static __declspec(noinline) HRESULT ReplayDispatch(', '    AgxD3d12MinmaxKey key = {};', '    /* AgxD3d12OwnerDispatch reads every SRV slot */')
        draw = cut('static __declspec(noinline) HRESULT ReplayDraw(', '    AgxD3d12MinmaxKey key = {};', '    if (!clear_count) return AgxD3d12OwnerDraw(owner, &draw);')
        self.run_program(REPLAY.replace('KEY', block(DDI, 'struct AgxD3d12MinmaxKey {') + ';', 1)
                         .replace('DISPATCH', dispatch, 1).replace('DRAW\n', draw, 1))

    def test_empty_boxes(self):
        base = (ROOT / 'tests/d3d12_volume_record_fixture.cpp').read_text().split('int main()')[0]
        base = base.replace('/* ACTUAL_RECORD_TYPES */', block(DDI, 'struct AgxD3d12TextureCopy {') + ';\n' +
                            block(DDI, 'struct AgxD3d12TextureRegionCopy {') + ';')
        code = plane_formats(DDI) + block(DDI, 'struct AgxD3d12CopySide {') + ';\n' + '\n'.join(block(DDI, m) for m in (
            'static bool CopySide(', 'static bool LineSubresource(', 'static void CopyLineTextureRegion(',
            'static void CopyVolumeTextureRegion(', 'static VOID APIENTRY CopyTextureRegion('))
        self.run_program(base.replace('/* ACTUAL_RECORDING */', code) + COPY_MAIN)

    def test_sm50_root_signature(self):
        base = heap_ranges.fill((ROOT / 'tests/d3d12_register_spaces_fixture.cpp').read_text(), DDI).split('static void root_descriptors(')[0]
        self.assertIn(BIND_STUB, base)
        extent = block(DDI, 'static UINT64 DescriptorHeapBytes(')
        resolve = 'static constexpr UINT kUnboundTable = 12u;\n'
        self.assertIn(resolve, DDI)
        resolve += '\n'.join(block(DDI, m) for m in ('static UINT MappedSlotLimit(', 'static UINT MappedRangeKind(',
                                                    'static UINT ResolveMappedRoot(', 'static UINT ResolveRoot('))
        base = base.replace(BIND_STUB, extent + '\n' + block(DDI, 'static UINT BindTable('))
        self.run_program(base.replace('/* PRODUCTION_ROOT_RESOLUTION */', resolve) + IDENTITY_MAIN)

    def test_a_signature_may_set_every_root_argument(self):
        # The state copy of an ExecuteIndirect must carry only the arguments in use.
        self.assertIn('static constexpr UINT kSignatureArguments = kRootArguments + kVertexBuffers + 2u;', DDI)
        execute = block(DDI, 'static VOID APIENTRY ExecuteIndirect(')
        self.assertIn('memcpy(&state.signature, signature, offsetof(AgxD3d12CommandSignature, argument) +', execute)
        self.assertNotIn('state.signature = *signature;', execute)


if __name__ == '__main__':
    unittest.main()
