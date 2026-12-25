"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
IASetVertexBuffers ignored slots 16 to 31 without an error, so a layout that
reads them drew without its vertex data. A draw carries 16 buffers: the
pipeline renumbers its slots and the draw gathers exactly those, while a
pipeline within slots 0..15 keeps its numbers and copies what it did before.
MinmaxVariant kept four variants per pipeline and drew later sampler
combinations with standard filtering; every combination must get its own
variant, at an address that stays valid, and all must be destroyed once.
The production code runs; each planted error must be detected.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from tests.test_d3d12_root_signature_identity import block

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'

FIXTURE = r'''
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <vector>
using UINT = unsigned; using UINT64 = uint64_t; using HRESULT = int; using VOID = void;
#define APIENTRY
#define S_OK 0
#define S_FALSE 1
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000e)
#define SUCCEEDED(x) ((x) >= 0)
#define HEAP_ZERO_MEMORY 8
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "SLOTS_FAIL line %d: %s\n", __LINE__, #x); std::exit(3); } } while (0)
#define AGX_LIST_BIT(m) 1ull
struct AgxD3d12Heap { UINT64 va; };
struct AgxD3d12Device { void *owner; };
struct D3D12DDI_VERTEX_BUFFER_VIEW { UINT64 BufferLocation; UINT SizeInBytes, StrideInBytes; };
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
struct D3D12DDIARG_INPUT_ELEMENT_DESC { UINT InputSlot, InputRegister; };
struct SRWLOCK { int held; };
static void AcquireSRWLockExclusive(SRWLOCK *l) { CHECK(!l->held); l->held = 1; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { CHECK(l->held); l->held = 0; }
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *, UINT) {}
static bool fail_alloc; static int blocks;
static int GetProcessHeap() { return 0; }
static void *HeapAlloc(int, int, size_t n) { if (fail_alloc) return nullptr; ++blocks; return std::calloc(1, n); }
static void HeapFree(int, int, void *p) { --blocks; std::free(p); }
static size_t copied;
static void *count_memcpy(void *d, const void *s, size_t n) { copied += n; return std::memcpy(d, s, n); }
#define memcpy count_memcpy
/* CONSTANTS */
struct AgxD3d12VertexBuffer { AgxD3d12Heap *heap; UINT64 offset; UINT stride, size; };
struct AgxD3d12CommandList {
    AgxD3d12Device *device; UINT64 state; HRESULT error;
    AgxD3d12VertexBuffer vb[kDrawVertexBuffers]; UINT vb_high_live;
    AgxD3d12VertexBuffer vb_high[kVertexBuffers - kDrawVertexBuffers];
};
static void ListError(AgxD3d12CommandList *l, HRESULT e) { l->error = e; }
static AgxD3d12Heap pool[64];
static AgxD3d12Heap *HeapAt(AgxD3d12Device *, UINT64 va, UINT64 *offset) { *offset = va & 0xff; return &pool[va >> 8]; }

enum { AGX_D3D12_HEAP_CS = 5, AGX_D3D12_HEAP_STAGES = 6, kSamplerSlots = 16, AGX_D3D12_SHADER_MINMAX = 1 };
struct AGX_D3D12_OWNER { int live, creates; };
struct AGX_D3D12_COMPUTE { int id, Bindings, SrvDimensions, UavDimensions; };
struct AGX_D3D12_GRAPHICS {
    int id, VsBindings, PsBindings, GsBindings, HsBindings, DsBindings;
    int VsSrvDimensions, PsSrvDimensions, GsSrvDimensions, HsSrvDimensions, DsSrvDimensions;
    int VsUavDimensions, PsUavDimensions, GsUavDimensions, HsUavDimensions, DsUavDimensions;
};
struct AGX_D3D12_ROOT_VIEWS {};
struct AGX_D3D12_GRAPHICS_DESC { unsigned Flags; unsigned char SlotMinmax[5][kSamplerSlots]; const AGX_D3D12_ROOT_VIEWS *Root; };
static const AGX_D3D12_ROOT_VIEWS *root_seen;
struct AgxD3d12PipelineState {
    SRWLOCK compile_lock; AGX_D3D12_COMPUTE compute; AGX_D3D12_GRAPHICS graphics; AGX_D3D12_GRAPHICS_DESC owner_desc;
    AGX_D3D12_ROOT_VIEWS root_views; struct AgxD3d12MinmaxVariant *minmax; UINT minmax_count; HRESULT compiled;
    UINT elements; D3D12DDIARG_INPUT_ELEMENT_DESC element[kPipelineElements]; UINT vb_packed, vb_slot[kPipelineElements];
    UINT *cs, cs_tag, ps_tag;
};
static HRESULT AgxD3d12OwnerCreateComputeRoot(AGX_D3D12_OWNER *o, UINT *, unsigned, const unsigned char *s, const AGX_D3D12_ROOT_VIEWS *root,
                                              AGX_D3D12_COMPUTE *c) { root_seen = root; *c = {}; c->id = s[0] | s[1] << 8; ++o->live; ++o->creates; return S_OK; }
static HRESULT AgxD3d12OwnerCreateGraphics(AGX_D3D12_OWNER *o, AGX_D3D12_GRAPHICS_DESC *d, AGX_D3D12_GRAPHICS *g) {
    root_seen = d->Root; *g = {}; g->id = d->SlotMinmax[1][0] | d->SlotMinmax[1][1] << 8; ++o->live; ++o->creates; return S_OK; }
static void AgxD3d12OwnerDestroyCompute(AGX_D3D12_OWNER *o, AGX_D3D12_COMPUTE *c) { if (c->id) --o->live; c->id = 0; }
static void AgxD3d12OwnerDestroyGraphics(AGX_D3D12_OWNER *o, AGX_D3D12_GRAPHICS *g) { if (g->id) --o->live; g->id = 0; }
/* PRODUCTION */
struct AgxD3d12Draw { AgxD3d12VertexBuffer vb[kDrawVertexBuffers]; };
static void gather(const AgxD3d12PipelineState *pso, const AgxD3d12CommandList *list, AgxD3d12Draw &draw) {
    /* GATHER */
}
struct Blob { D3D12DDIARG_INPUT_ELEMENT_DESC element[kPipelineElements]; };
static void serialize(const AgxD3d12PipelineState *pso, Blob *blob) {
    /* SERIALIZE */
}
static void destroy(AgxD3d12Device *device, AgxD3d12PipelineState *pso) {
    /* DESTROY */
}
static void set(AgxD3d12CommandList &l, UINT start, std::vector<UINT> heaps) {
    std::vector<D3D12DDI_VERTEX_BUFFER_VIEW> v;
    for (UINT h : heaps) v.push_back({h ? UINT64(h) << 8 | 4 : 0, 100, 12});
    IASetVertexBuffers({&l}, start, UINT(v.size()), v.data());
}
static AgxD3d12PipelineState layout(std::vector<UINT> slots) {
    AgxD3d12PipelineState p = {};
    for (UINT s : slots) { p.element[p.elements] = {s, p.elements}; ++p.elements; }
    PackVertexSlots(&p);
    return p;
}
static void slots() {
    AgxD3d12CommandList l = {}; std::memset(l.vb_high, 0xa5, sizeof(l.vb_high));
    AgxD3d12Draw d;
    /* 0..15: same numbers, same bytes as a plain copy; the state copy leaves vb_high out */
    AgxD3d12PipelineState low = layout({0, 15, 3, 3});
    CHECK(!low.vb_packed && low.element[1].InputSlot == 15);
    IASetVertexBuffers({&l}, 0, 32, nullptr); /* a reset that names every slot */
    CHECK(!l.error && !l.vb_high_live);
    set(l, 0, {1, 2, 3, 4}); set(l, 15, {16});
    CHECK(!l.error && !l.vb_high_live);
    copied = 0; gather(&low, &l, d);
    CHECK(copied == 16 * sizeof(AgxD3d12VertexBuffer) && !std::memcmp(d.vb, l.vb, sizeof(d.vb)));
    AgxD3d12CommandList copy;
    copied = 0; CopyListState(&copy, &l);
    CHECK(copied == offsetof(AgxD3d12CommandList, vb_high) && !copy.vb_high_live && copy.vb[15].heap == &pool[16]);
    /* a slot above 15 that nothing set reads as empty */
    AgxD3d12PipelineState high = layout({31, 0, 16, 31, 5});
    CHECK(high.vb_packed == 4);
    std::memset(static_cast<void *>(&d), 0xff, sizeof(d)); gather(&high, &l, d);
    CHECK(!d.vb[high.element[0].InputSlot].heap && d.vb[high.element[1].InputSlot].heap == &pool[1]);
    /* one call across the boundary */
    set(l, 14, {15, 16, 17, 18}); set(l, 31, {32});
    CHECK(!l.error && l.vb_high_live && !l.vb_high[2].heap);
    CopyListState(&copy, &l);
    std::memset(static_cast<void *>(&d), 0xff, sizeof(d)); gather(&high, &copy, d);
    const UINT want[] = {32, 1, 17, 32, 0};
    for (UINT i = 0; i < 5; ++i) {
        const AgxD3d12VertexBuffer &b = d.vb[high.element[i].InputSlot];
        CHECK(b.heap == (want[i] ? &pool[want[i]] : nullptr) && (!want[i] || (b.offset == 4 && b.stride == 12 && b.size == 100)));
    }
    for (UINT i = high.vb_packed; i < kDrawVertexBuffers; ++i) CHECK(!d.vb[i].heap);
    /* unbind, and slots outside 0..31 */
    IASetVertexBuffers({&l}, 16, 1, nullptr);
    CHECK(!l.vb_high[0].heap && l.vb_high[1].heap == &pool[18] && !l.error);
    set(l, 32, {}); CHECK(!l.error);
    set(l, 31, {1, 2}); CHECK(l.error == E_INVALIDARG && l.vb_high[15].heap == &pool[32]);
    l.error = 0; set(l, 0xffffffffu, {1, 2}); CHECK(l.error == E_INVALIDARG);
    /* 16 different high slots fill the draw; a slot above 31 stays for the owner to refuse */
    std::vector<UINT> all; for (UINT s = 16; s < 32; ++s) all.push_back(s);
    CHECK(layout(all).vb_packed == 16);
    CHECK(!layout({16, 32}).vb_packed && layout({16, 32}).element[1].InputSlot == 32);
    /* a serialized pipeline names the application's slots and packs again */
    Blob blob; serialize(&high, &blob);
    const UINT original[] = {31, 0, 16, 31, 5};
    for (UINT i = 0; i < 5; ++i) CHECK(blob.element[i].InputSlot == original[i] && blob.element[i].InputRegister == i);
}
static void variants() {
    AGX_D3D12_OWNER owner = {}; AgxD3d12Device device = {&owner};
    for (int compute = 0; compute < 2; ++compute) {
        AgxD3d12PipelineState p = {}; p.compiled = S_OK; p.owner_desc.Root = &p.root_views;
        std::vector<void *> got; std::set<void *> seen;
        const auto key = [&](int i) { AgxD3d12MinmaxKey k = {}; k.slot[compute ? 5 : 1][0] = 2; k.slot[compute ? 5 : 1][1] = (unsigned char)i; return k; };
        const auto id = [&](void *v) { return compute ? static_cast<AGX_D3D12_COMPUTE *>(v)->id : static_cast<AGX_D3D12_GRAPHICS *>(v)->id; };
        for (int i = 0; i < 40; ++i) { got.push_back(MinmaxVariant(&owner, &p, key(i), compute)); CHECK(got.back()); seen.insert(got.back()); }
        CHECK(seen.size() == 40 && owner.live == 40 && p.minmax_count == 40);
        const int creates = owner.creates;
        for (int i = 0; i < 40; ++i) CHECK(MinmaxVariant(&owner, &p, key(i), compute) == got[i] && id(got[i]) == (2 | i << 8));
        CHECK(owner.creates == creates && root_seen == &p.root_views);
        /* with a root view unset: its own variant, compiled without the marks that drop bounds checks */
        AgxD3d12MinmaxKey unset = key(3); unset.checked = 1; void *const checked = MinmaxVariant(&owner, &p, unset, compute);
        CHECK(checked && !seen.count(checked) && !root_seen && owner.creates == creates + 1 && p.owner_desc.Root == &p.root_views);
        CHECK(MinmaxVariant(&owner, &p, unset, compute) == checked && MinmaxVariant(&owner, &p, key(3), compute) == got[3] && owner.creates == creates + 1);
        fail_alloc = true; CHECK(!MinmaxVariant(&owner, &p, key(99), compute)); fail_alloc = false;
        CHECK(MinmaxVariant(&owner, &p, key(99), compute));
        destroy(&device, &p);
        CHECK(!owner.live && !blocks && !p.minmax);
        p = {}; p.compiled = S_FALSE; CHECK(!MinmaxVariant(&owner, &p, key(1), compute) && !blocks);
    }
}
int main() { slots(); variants(); std::puts("SLOTS_PASS"); }
'''
PLANTED = {
    'slots 16 to 31 ignored': ('AgxD3d12VertexBuffer &vb = SetVertexSlot(list, start + i);',
                               'if (start + i >= 16u) break; AgxD3d12VertexBuffer &vb = SetVertexSlot(list, start + i);'),
    'slots not packed': ('high |= pso->element[i].InputSlot >= kPipelineElements;', ''),
    'vb_high read before it is set': ('return list->vb_high_live ? ', 'return true ? '),
    'state copy drops live high slots': ('from->vb_high_live ? sizeof(*to) : offsetof(', 'false ? sizeof(*to) : offsetof('),
    'unbinding makes the upper half live': ('if (!bound && start + i >= kDrawVertexBuffers && !list->vb_high_live) continue;', ''),
    'state copy always whole': ('from->vb_high_live ? sizeof(*to) : offsetof(', 'true ? sizeof(*to) : offsetof('),
    'serialized with packed slots': ('i = 0; pso->vb_packed && i < pso->elements; ++i) /*', 'i = 0; false && i < pso->elements; ++i) /*'),
    'four variants': ('v || pso->compiled != S_OK ? nullptr', 'v || pso->minmax_count >= 4u || pso->compiled != S_OK ? nullptr'),
}


def between(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


class VertexSlots(unittest.TestCase):
    def setUp(self):
        self.source = DDI.read_text()

    def run_source(self, s):
        constants = '\n'.join(re.search(r'static constexpr UINT ' + n + r' = [^;]+;', s).group(0)
                              for n in ('kPipelineElements', 'kVertexBuffers', 'kDrawVertexBuffers'))
        names = ('static void CopyListState(', 'static AgxD3d12VertexBuffer &SetVertexSlot(', 'static AgxD3d12VertexBuffer VertexSlot(',
                 'static VOID APIENTRY IASetVertexBuffers(', 'static void PackVertexSlots(')
        production = '\n'.join(block(s, n) for n in names) + '\n' + between(s, 'struct AgxD3d12MinmaxKey {', 'static void *MinmaxVariant(')
        production += block(s, 'static void *MinmaxVariant(')
        fixture = FIXTURE.replace('/* CONSTANTS */', constants).replace('/* PRODUCTION */', production)
        fixture = fixture.replace('/* GATHER */', between(s, '    if (!pso->vb_packed) memcpy(draw.vb', '    if (pso->so.declared)'))
        fixture = fixture.replace('/* SERIALIZE */', between(s, '    memcpy(blob->element, pso->element', '    blob->so = pso->so;'))
        fixture = fixture.replace('/* DESTROY */', block(s, '    if (pso && pso->minmax) {'))
        with tempfile.TemporaryDirectory(prefix='agx-vertex-slots-') as directory:
            cpp, exe = Path(directory) / 'slots.cpp', Path(directory) / 'slots'
            cpp.write_text(fixture)
            build = subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-g', '-fsanitize=address,undefined',
                                    '-fno-sanitize-recover=all', str(cpp), '-o', str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stderr)
            return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

    def test_slots_and_variants(self):
        run = self.run_source(self.source)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn('SLOTS_PASS', run.stdout)

    def test_planted_errors_are_detected(self):
        for name, (good, bad) in PLANTED.items():
            with self.subTest(name):
                self.assertEqual(self.source.count(good), 1)
                run = self.run_source(self.source.replace(good, bad))
                self.assertNotEqual(run.returncode, 0, name)
                self.assertIn('SLOTS_FAIL', run.stderr)

    def test_the_wiring_around_the_extracts(self):
        s = self.source
        # CopyListState copies up to vb_high, so it must stay the last member
        self.assertRegex(block(s, 'struct AgxD3d12CommandList {'), r'AgxD3d12VertexBuffer vb_high\[[^\]]+\];\s*\}$')
        self.assertIn('AgxD3d12VertexBuffer vb[kDrawVertexBuffers];', block(s, 'struct AgxD3d12Draw {'))
        self.assertIn('list->vb_high_live = 0;', block(s, 'static VOID APIENTRY ResetCommandList('))
        self.assertEqual(s.count('PackVertexSlots(pso);'), 2)
        self.assertEqual((s.count('CopyListState(&state.list, list);'), s.count('CopyListState(scratch, &state.list);')), (1, 1))


if __name__ == '__main__':
    unittest.main()
