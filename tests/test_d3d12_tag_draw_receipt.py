"""EXP3361: the same pixel shader draws a right and a wrong picture.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?  The receipt is read to decide
whether the state was lost before the driver or in it, so each word must be what
its comment names. The constants come from memory of the application: a read past
the view, past the buffer or of memory without a CPU address would end the
program that is being looked at. Without the switch there must be no line.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'

FIXTURE = r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
using UINT = unsigned; using HRESULT = int; using LONG = int; using DWORD = unsigned; using DXGI_FORMAT = int;
#define S_OK 0
#define AGX_D3D12_SRV_SLOTS 128
#define AGX_D3D12_SAMPLER_SLOTS 16
#define AGX_D3D12_CBV_SLOTS 14
struct pipe_resource { unsigned width0; uint16_t height0; };
/* TYPES */
struct AGX_D3D12_GRAPHICS { unsigned BlendReceipt; unsigned long long StatsHash[5]; };
struct AGX_D3D12_DRAW { AGX_D3D12_GRAPHICS *Pipeline; unsigned NumRtvs; struct { DXGI_FORMAT Format; } Rtv[8];
  struct { const AGX_D3D12_CBV *Cbvs; const AGX_D3D12_SRV *Srvs; const AGX_D3D12_SAMPLER *Samplers; unsigned SrvCount; } Ps; };
struct AGX_D3D12_OWNER { UINT TagReceipts; };
static const char *setting; static unsigned lines; static UINT word[22];
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static DWORD GetEnvironmentVariableA(const char *n, char *o, size_t c) {
  assert(!strcmp(n, "APPLE_AGX_D3D12_DRAW_TRACE_TAG"));
  if (!setting) return 0;
  if (strlen(setting) >= c) return (DWORD)strlen(setting) + 1;
  strcpy(o, setting); return (DWORD)strlen(setting); }
static void AdmissionUmdDiagnostic(const char *stage, HRESULT, const UINT *v, UINT n) {
  assert(!strcmp(stage, "measure-d3d12-tag-draw") && n == 22); ++lines; memcpy(word, v, sizeof(word)); }
/* RECEIPT */
int main(int argc, char **argv) {
  setting = argc > 2 ? argv[2] : nullptr;
  const UINT tag = draw_trace_tag();
  assert(tag == strtoul(argv[1], nullptr, 16) && draw_trace_tag() == tag);
  if (tag != 0x6e59202fu) return 0;
  AGX_D3D12_CBV cbv[AGX_D3D12_CBV_SLOTS] = {}; AGX_D3D12_SRV srv[AGX_D3D12_SRV_SLOTS] = {}; AGX_D3D12_SAMPLER sampler[AGX_D3D12_SAMPLER_SLOTS] = {};
  AGX_D3D12_GRAPHICS pso = {0x78000001u, {0xaabbccddull, 2, 3, 4, 0x112233446e59202full}};
  AGX_D3D12_DRAW draw = {&pso, 1, {{87}}, {cbv, srv, sampler, 0}};
  AGX_D3D12_OWNER owner = {};
  const UINT none[22] = {0, (UINT)(uintptr_t)&pso, 0xaabbccddu, 0x78000001u, 1u | 87u << 8, ~0u, 0, 0, 0, 0, ~0u, 0, 0, ~0u};
  tag_receipt(&owner, &draw, tag); assert(lines == 1 && !memcmp(word, none, sizeof(none)));
  draw.NumRtvs = 0; tag_receipt(&owner, &draw, tag); assert(word[0] == 1 && !word[4]); draw.NumRtvs = 1;
  pso.StatsHash[4] = 5; tag_receipt(&owner, &draw, tag); assert(lines == 2); pso.StatsHash[4] = tag;
  /* the first texture, not a buffer view before it, nor one past the count */
  pipe_resource image = {256, 64}; AGX_D3D12_BUFFER texture = {&image, 0, nullptr, 1}, plain = {&image, 0, nullptr, 1};
  srv[0].Buffer = &plain; srv[3].Buffer = &texture; srv[3].Texture = 1; srv[3].Format = 91; srv[3].ComponentMapping = 0x1688; srv[3].FirstLevel = 1; srv[3].Levels = 2;
  sampler[2].Valid = 1; sampler[2].Filter = 0x15; sampler[2].AddressU = 1; sampler[2].AddressV = 3; sampler[2].AddressW = 4;
  draw.Ps.SrvCount = 3; tag_receipt(&owner, &draw, tag); assert(word[5] == ~0u);
  draw.Ps.SrvCount = 4; tag_receipt(&owner, &draw, tag);
  const UINT want[] = {3, 91, 0x1688, 256u | 64u << 16, 1u | 2u << 16, 2, 0x15, 0x431, ~0u};
  assert(!memcmp(word + 5, want, sizeof(want)));
  /* constants: root data, a buffer, its end, the view's end, no CPU address, an offset outside */
  const auto constants = [&](UINT first, UINT count, UINT value) {
    owner.TagReceipts = 0; tag_receipt(&owner, &draw, tag); assert(word[13] == first);
    for (UINT i = 0; i < 8; ++i) assert(word[14 + i] == (i < count ? value + i : 0u)); };
  UINT *data = static_cast<UINT *>(malloc(48)); for (UINT i = 0; i < 12; ++i) data[i] = 100 + i; /* the sanitizer watches its end */
  cbv[1].Data = data + 9; cbv[1].Bytes = 12; constants(1 | 3 << 8, 3, 109);
  cbv[1].Data = data; cbv[1].Bytes = 48; constants(1 | 8 << 8, 8, 100);
  AGX_D3D12_BUFFER buffer = {&image, 0, data, 48};
  cbv[0].Buffer = &buffer; constants(0 | 8 << 8, 8, 100);
  cbv[0].Offset = 32; constants(0 | 4 << 8, 4, 108);
  cbv[0].Bytes = 256; constants(0 | 4 << 8, 4, 108);
  cbv[0].Bytes = 8; constants(0 | 2 << 8, 2, 108);
  cbv[0].Offset = 64; constants(0, 0, 0);
  cbv[0].Offset = 32; buffer.Cpu = nullptr; constants(0 | 1 << 16, 0, 0);
  lines = 0; owner.TagReceipts = 0;
  for (int i = 0; i < 100; ++i) tag_receipt(&owner, &draw, tag);
  assert(lines == 16 && word[0] == 15);
  free(data);
}
'''


class TagDrawReceipt(unittest.TestCase):
    def test_words_limits_and_the_switch(self):
        text = OWNER.read_text()
        header = (OWNER.parent / 'agx_d3d12_windows.h').read_text()
        types = []
        for name in ('BUFFER', 'CBV', 'SRV', 'SAMPLER'):
            end = header.index(f'}} AGX_D3D12_{name};')
            types.append(header[header.rindex('typedef struct {', 0, end):end] + f'}} AGX_D3D12_{name};')
        code = block(text, 'static UINT draw_trace_tag(') + '\n' + block(text, 'static void tag_receipt(')
        with tempfile.TemporaryDirectory() as directory:
            unit, program = Path(directory) / 'tag.cpp', Path(directory) / 'tag'
            unit.write_text(FIXTURE.replace('/* TYPES */', '\n'.join(types)).replace('/* RECEIPT */', code))
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror',
                            '-fsanitize=address,undefined', unit, '-o', program], check=True)
            for want, *setting in (['0'], ['0', '0'], ['0', 'x'], ['0', '6e59202fz'], ['0', '000000006e59202f'],
                                   ['6e59202f', '6e59202f'], ['6e59202f', '0x6E59202F']):
                with self.subTest(setting):
                    subprocess.run([program, want, *setting], check=True)

    def test_each_present_starts_a_new_count_and_no_line_without_the_switch(self):
        text = OWNER.read_text()
        self.assertIn('owner->TagReceipts = 0;', block(text, 'extern "C" HRESULT AgxD3d12OwnerPreparePresent('))
        self.assertEqual(text.count('tag_receipt(owner, draw, '), 1)
        self.assertIn('if (const UINT tag = draw_trace_tag()) tag_receipt(owner, draw, tag);', text)

    def test_the_blend_word(self):
        """Every field keeps its own bits, for the largest value D3D12 has for it."""
        line = OWNER.read_text().split('graphics->BlendReceipt = ', 1)[1].split(';', 1)[0]
        main = '''#include <cassert>
struct Rt { int BlendEnable; unsigned Src, Dst, Op, SrcAlpha, DstAlpha, OpAlpha, WriteMask; };
struct Desc { int LogicOpEnable, AlphaToCoverage; } d, *desc = &d;
static unsigned word(Rt rt0) { return %s; }
int main() {
  const unsigned part[] = {word({1}), word({0, 19}), word({0, 0, 19}), word({0, 0, 0, 5}), word({0, 0, 0, 0, 19}),
                           word({0, 0, 0, 0, 0, 19}), word({0, 0, 0, 0, 0, 0, 5}), word({0, 0, 0, 0, 0, 0, 0, 15})};
  const unsigned want[] = {1u, 19u << 1, 19u << 6, 5u << 11, 19u << 14, 19u << 19, 5u << 24, 15u << 27};
  unsigned all = 0;
  for (int i = 0; i < 8; ++i) { assert(part[i] == want[i] && !(all & part[i])); all |= part[i]; }
  d.AlphaToCoverage = 1; assert(word({}) == 1u << 31); d = {1, 0}; assert(word({}) == 1u << 31);
}''' % line
        with tempfile.TemporaryDirectory() as directory:
            unit, program = Path(directory) / 'blend.cpp', Path(directory) / 'blend'
            unit.write_text(main)
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror', '-Wno-missing-field-initializers',
                            unit, '-o', program], check=True)
            subprocess.run([program], check=True)


if __name__ == '__main__':
    unittest.main()
