"""C87 (D3D12-C87-resolve-region.md): ResourceResolveSubresourceRegion
records an AVERAGE colour resolve of a region; the geometry rules live in
agx_d3d12_resolve_region.h and are compiled and run on the host."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
SOURCE = D3D12 / 'agx_d3d12_ddi.cpp'
HELPER = D3D12 / 'agx_d3d12_resolve_region.h'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
WINSYS_H = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.h'
PROBE = ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe.c'

# (mode, has_rect, left, top, right, bottom, src_w, src_h, dst_x, dst_y, dst_w, dst_h)
# -> (refusal, src_x, src_y, dst_x, dst_y, width, height)
CASES = [
    ((3, 0, 0, 0, 0, 0, 64, 64, 0, 0, 64, 64), (0, 0, 0, 0, 0, 64, 64)),       # NULL rect = whole source
    ((3, 1, 8, 8, 24, 24, 64, 64, 40, 24, 64, 64), (0, 8, 8, 40, 24, 16, 16)),  # the probe's region
    ((3, 1, 0, 0, 64, 64, 64, 64, 0, 0, 64, 64), (0, 0, 0, 0, 0, 64, 64)),     # rect = whole source
    ((3, 1, 8, 8, 8, 24, 64, 64, 0, 0, 64, 64), (0, 0, 0, 0, 0, 0, 0)),        # empty: nothing recorded
    ((0, 0, 0, 0, 0, 0, 64, 64, 0, 0, 64, 64), (8, 0, 0, 0, 0, 0, 0)),         # DECOMPRESS refused
    ((1, 0, 0, 0, 0, 0, 64, 64, 0, 0, 64, 64), (8, 0, 0, 0, 0, 0, 0)),         # MIN refused
    ((2, 0, 0, 0, 0, 0, 64, 64, 0, 0, 64, 64), (8, 0, 0, 0, 0, 0, 0)),         # MAX refused
    ((5, 0, 0, 0, 0, 0, 64, 64, 0, 0, 64, 64), (8, 0, 0, 0, 0, 0, 0)),         # sampler feedback refused
    ((3, 1, 24, 8, 8, 24, 64, 64, 0, 0, 64, 64), (9, 0, 0, 0, 0, 0, 0)),       # inverted
    ((3, 1, -1, 0, 8, 8, 64, 64, 0, 0, 64, 64), (9, 0, 0, 0, 0, 0, 0)),        # negative left
    ((3, 1, 0, 0, 65, 8, 64, 64, 0, 0, 64, 64), (9, 0, 0, 0, 0, 0, 0)),        # past the source
    ((3, 1, 0, 0, 16, 16, 64, 64, 49, 0, 64, 64), (10, 0, 0, 0, 0, 0, 0)),     # past the destination
    ((3, 1, 0, 0, 16, 16, 64, 64, 48, 48, 64, 64), (0, 0, 0, 48, 48, 16, 16)), # exactly at the edge
    ((3, 0, 0, 0, 0, 0, 64, 64, 0, 0, 32, 32), (10, 0, 0, 0, 0, 0, 0)),        # whole source into a smaller level
    ((3, 1, 0, 0, 16, 16, 64, 64, 0xffffffff, 0, 64, 64), (10, 0, 0, 0, 0, 0, 0)),  # no 32-bit wrap
]

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "agx_d3d12_resolve_region.h"
int main(int argc, char **argv) {
    long v[12];
    for (int i = 0; i < 12; ++i) v[i] = strtol(argv[i + 1], 0, 0);
    AGX_D3D12_RESOLVE_REGION r = {0};
    unsigned refusal = agx_d3d12_resolve_region((unsigned)v[0], (int)v[1], v[2], v[3], v[4], v[5],
        (unsigned)v[6], (unsigned)v[7], (unsigned)strtoul(argv[9], 0, 0), (unsigned)strtoul(argv[10], 0, 0),
        (unsigned)v[10], (unsigned)v[11], &r);
    if (refusal) r = (AGX_D3D12_RESOLVE_REGION){0};
    printf("%u %u %u %u %u %u %u\n", refusal, r.src_x, r.src_y, r.dst_x, r.dst_y, r.width, r.height);
    return 0;
}
'''


def function(source, head):
    body = source[source.index(head):]
    return body[:body.index('\n}\n')]


class ResolveRegionGeometry(unittest.TestCase):
    def test_helper_cases(self):
        self.assertTrue(HELPER.exists(), 'agx_d3d12_resolve_region.h missing')
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('no host C compiler')
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'h.c'
            exe = Path(tmp) / 'h'
            src.write_text(HARNESS)
            subprocess.run([cc, '-std=c99', '-Wall', '-Werror', '-I', str(D3D12), str(src), '-o', str(exe)],
                           check=True)
            for args, expected in CASES:
                out = subprocess.run([str(exe), *map(str, args)], check=True, capture_output=True, text=True)
                self.assertEqual(tuple(int(x) for x in out.stdout.split()), expected, args)

    def test_helper_is_plain_c(self):
        # the UMD includes it; no u_format.h or Windows types in the rule
        text = HELPER.read_text()
        self.assertNotIn('#include', text.replace('#include <stdint.h>', ''))
        self.assertIn('static inline unsigned agx_d3d12_resolve_region(', text)


class ResolveRegionRecordReplay(unittest.TestCase):
    def setUp(self):
        self.source = SOURCE.read_text()

    def test_0033_table_assigns_the_region_resolve(self):
        fill = function(self.source, 'static void FillD3D12DDI_COMMAND_LIST_FUNCS_3D_0033(')
        self.assertIn('AGX_ASSIGN(D3D12DDI_COMMAND_LIST_FUNCS_3D_0033, pfnResourceResolveSubresourceRegion, '
                      'ResolveSubresourceRegion0033);', fill)
        self.assertNotIn('AGX_REJECT(D3D12DDI_COMMAND_LIST_FUNCS_3D_0033, pfnResourceResolveSubresourceRegion)', fill)
        self.assertIn('static_assert(std::is_same_v<decltype(&ResolveSubresourceRegion0033), '
                      'PFND3D12DDI_RESOURCERESOLVESUBRESOURCEREGION_0027>);', self.source)

    def test_record_uses_the_helper_and_reports_refusals(self):
        record = function(self.source, 'static VOID APIENTRY ResolveSubresourceRegion0033(')
        self.assertIn('agx_d3d12_resolve_region(', record)
        self.assertIn('"measure-d3d12-resolve-region"', record)
        self.assertIn('ListError(list, E_INVALIDARG)', record)
        self.assertIn('list->commands >= kListCommands', record)
        self.assertIn('slot->kind = kCommandResolve;', record)
        self.assertIn('r.region = 1u;', record)
        # the subresource checks of the validated C32 record
        self.assertIn('d->type != D3D12DDI_RT_TEXTURE2D || s->type != D3D12DDI_RT_TEXTURE2D', record)
        self.assertIn('dst_sub >= d->levels * d->layers || src_sub >= s->levels * s->layers', record)
        # the C32 record leaves region 0 (zeroed slot), and keeps its owner call
        c32 = function(self.source, 'static VOID APIENTRY ResolveSubresource(')
        self.assertNotIn('region', c32)

    def test_replay_dispatches_on_region(self):
        replay = function(self.source, 'static HRESULT ReplayAndSubmit(')
        branch = replay[replay.index('command.kind == kCommandResolve'):]
        branch = branch[:branch.index('} else if')]
        self.assertIn('r.region ? AgxD3d12OwnerResolveRegion(', branch)
        self.assertIn('AgxD3d12OwnerResolve(owner, &dst, r.dst_level, r.dst_layer, &src, r.src_layer, r.format)',
                      branch)

    def test_owner_region_blit_checks_boxes(self):
        header = WINSYS_H.read_text()
        self.assertIn('HRESULT AgxD3d12OwnerResolveRegion(', header)
        owner = function(WINSYS.read_text(), 'extern "C" HRESULT AgxD3d12OwnerResolveRegion(')
        self.assertIn('is_format_supported', owner)  # agx_blit traps on an unsupported blit
        self.assertIn('static_cast<uint64_t>(src_x) + width > s->width0', owner)
        self.assertIn('static_cast<uint64_t>(dst_x) + width > level_extent(d->width0, dst_level)', owner)
        self.assertIn('blit.filter = PIPE_TEX_FILTER_NEAREST;', owner)
        self.assertIn('owner->Context->blit(owner->Context, &blit);', owner)

    def test_probe_step(self):
        probe = PROBE.read_text()
        self.assertIn('run_isolated(adapter, "C87A", step_c87a);', probe)
        self.assertIn('{"C87A", step_c87a}', probe)
        self.assertRegex(probe, r'AGX_D3D12_C87A: %s')


if __name__ == '__main__':
    unittest.main()
