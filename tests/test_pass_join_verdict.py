"""WHAT REAL BUG WILL THIS TEST CATCH?

The verdict of the PASS-JOIN pixel probe says PASS although an arm is missing or cut short, the pixels of the two arms
differ, the probe itself failed, or the driver never joined a pass of a kind the probe is there for (then equal pixels
prove nothing); a partial render of an earlier run is counted as one of this run; or the probe has no step that can
give a pass the verdict asks for.
"""
from pathlib import Path
import os
import re
import subprocess
import sys
import tempfile
import unittest

from test_dxbc_to_nir import local_tree

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools/passjoin'))
import verdict as V  # noqa: E402

PROBE = ROOT / 'drivers/apple-agx/windows/icd/agx_d3d12_probe_passjoin.h'



def row(joins, cause='', size=256, samples=1, depth=0, views=(0x54,), clear=0, draws=3):
    """a measure-d3d12-pass-end receipt (agx_win32_pass_end.h)"""
    words = [int.from_bytes(cause.encode().ljust(24, b'\0')[i:i + 4], 'little') for i in range(0, 24, 4)]
    values = [draws, size | size << 16, clear, 4, samples | 1 << 8 | len(views) << 24, *words, *((9, 0x12) if depth else (0, 0))]
    for view in views:
        values += [10, view]
    return ' '.join(f'{v:08x}' for v in values + [joins])


# one row for each thing the verdict asks for, by its name there
JOINED = {
    '4 samples, opened by the linear view': dict(samples=4),
    '4 samples, opened by the sRGB view': dict(samples=4, views=(0x15d,)),
    'two targets': dict(views=(0x54, 0x15a)),
    'a depth buffer': dict(depth=1),
    'triangles, opened by the linear view': dict(size=1024),
    'triangles, opened by the sRGB view': dict(size=1024, views=(0x15a,)),
    'ended by a clear': dict(cause='Joined views: clear'),
    'ended by a read of its depth': dict(cause='Joined views: read', depth=1),
}


# a pass of the case stencil-clears: the stencil clear is its clear value while depth is loaded
STENCIL = row(0, clear=2, depth=1)


def completion(sequence, submit):
    return f'measure-gpu-completion hr=0x00000000 pid=1 tid=2 session=1 qpc=9999 {sequence:08x} 00000000 0 0 0 0 0 {submit:08x} 00000000 0 0 0 0\r\n'


def tvb(sequence, overflows):
    return f'measure-gpu-tvb hr=0x00000000 pid=1 tid=2 session=1 qpc=9999 {sequence:08x} 00000000 {overflows:08x} 00000000\r\n'


def passes(rows):
    return ''.join(f'measure-d3d12-pass-end hr=0x00000000 pid=1 tid=2 session=1 qpc={1000 + i} {r}\r\n' for i, r in enumerate(rows))


class Verdict(unittest.TestCase):
    def judge(self, change=None):
        files = {}
        joined = [row(5, **kind) for name, kind in JOINED.items() for _ in range(V.READ_CUTS if 'read' in name else 1)]
        for name, rows in (('on', [row(0), *joined, STENCIL]), ('off', [row(0), row(0, clear=2, depth=1, draws=0)])):
            files[f'tool-pj-{name}-std.txt'] = ''.join(
                f'PASSJOIN_CASE {c} hr=0x00000000 wrong=0 filled=9 hash={i:016x}\r\n' for i, c in enumerate(V.CASES)) + 'AGX_D3D12_PASSJOIN: PASS\r\n'
            # sequences 1 and 2 were submitted before the first pass of this run
            files[f'tool-pj-{name}-umd.log'] = (
                completion(1, 500) + tvb(1, 3) + completion(2, 900) + tvb(2, 7) + passes(rows) +
                completion(3, 1000) + tvb(3, 7) + completion(4, 1001) + tvb(4, 9))
        if change:
            change(files)
        with tempfile.TemporaryDirectory(prefix='pj-verdict-') as td:
            for name, text in files.items():
                (Path(td) / name).write_bytes(text.encode())
            return V.verdict(Path(td))

    def swap(self, name, old, new):
        def change(files):
            assert old in files[name], old
            files[name] = files[name].replace(old, new, 1)
        return self.judge(change)[0]

    def test_good_evidence_passes(self):
        code, text = self.judge()
        self.assertEqual(code, 0, text)
        self.assertIn('joined passes 15 changes of view 75 partial renders 2', text[0])

    def test_bad_evidence_does_not(self):
        on, off, log = 'tool-pj-on-std.txt', 'tool-pj-off-std.txt', 'tool-pj-on-umd.log'
        self.assertEqual(self.swap(on, 'hash=0000000000000002', 'hash=0000000000000012'), 1)
        self.assertEqual(self.swap(on, 'wrong=0', 'wrong=1'), 1)
        self.assertEqual(self.swap(on, 'filled=9', 'filled=0'), 1)
        self.assertEqual(self.swap(off, 'PASSJOIN: PASS', 'PASSJOIN: FAIL'), 1)
        self.assertEqual(self.swap(on, 'PASSJOIN: PASS', 'PASSJOIN: PASS (one expected value planted wrong)'), 1)
        self.assertEqual(self.swap('tool-pj-off-umd.log', row(0), row(1)), 1)
        self.assertEqual(self.swap(on, 'AGX_D3D12_PASSJOIN: PASS\r\n', ''), 2)
        self.assertEqual(self.judge(lambda files: files.update({log: files[log].replace(row(0), row(0)[:-9])}))[0], 2)  # an older driver
        self.assertEqual(self.swap(on, 'PASSJOIN_CASE triangles', 'PASSJOIN_CASX triangles'), 2)
        for name in (on, log):
            self.assertEqual(self.judge(lambda files: files.pop(name))[0], 2)
            self.assertEqual(self.judge(lambda files: files.__setitem__(name, ''))[0], 2)

    def test_every_kind_of_joined_pass_is_needed(self):
        log = 'tool-pj-on-umd.log'
        for name, kind in JOINED.items():
            with self.subTest(name):
                code, text = self.judge(lambda files: files.update({log: files[log].replace(row(5, **kind), row(0, **kind))}))
                self.assertEqual(code, 1)
                self.assertTrue(any(name in line for line in text), text)
        # the stencil clear of a pass of its own, or one inside a pass although it is switched off
        self.assertEqual(self.swap(log, STENCIL, row(0, clear=2, depth=1, draws=0)), 1)
        self.assertEqual(self.swap('tool-pj-off-umd.log', row(0), STENCIL), 1)
        # one read that did not end its pass
        self.assertEqual(self.swap(log, row(5, **JOINED['ended by a read of its depth']), row(5, depth=1)), 1)

    def test_partial_renders_of_an_earlier_run_do_not_count(self):
        log = 'tool-pj-on-umd.log'
        code, text = self.judge(lambda files: files.update({log: files[log].replace(tvb(4, 9), tvb(4, 7))}))
        self.assertEqual(code, 0)
        self.assertIn('partial renders 0', text[0])
        self.assertTrue(any('no partial render' in line for line in text), text)

    def test_the_views_are_those_of_mesa(self):
        build, mesa = local_tree('accelerated-desktop-ad03', 'mesa-build'), local_tree('reference', 'mesa')
        if not build or not mesa:
            self.skipTest('host Mesa unavailable')
        source = ('#include <stdio.h>\n#include "util/format/u_formats.h"\nint main(void) { printf("%d %d %d %d", PIPE_FORMAT_R8G8B8A8_UNORM, '
                  'PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_B8G8R8A8_SRGB); }\n')
        out = self.run_c(source, '-I', str(mesa / 'src'), '-I', str(mesa / 'include'), '-I', str(build / 'src')).split()
        self.assertEqual(([int(v) for v in out[:2]], [int(v) for v in out[2:]]), (list(V.LINEAR), list(V.SRGB)))

    def run_c(self, source, *flags):
        with tempfile.TemporaryDirectory(prefix='pj-steps-') as td:
            path, exe = Path(td) / 'a.c', Path(td) / 'a'
            path.write_text(source)
            build = subprocess.run([os.environ.get('CC', 'clang'), '-w', *flags, str(path), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            return subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout

    def test_the_probe_has_the_steps_the_verdict_asks_for(self):
        """The probe's own step generator: which cases change the view between two draws of one pass."""
        text = PROBE.read_text()
        cut = lambda first, last: text[text.index(first):text.index(last, text.index(first)) + len(last)]
        random = (PROBE.parent / 'agx_d3d12_probe.c').read_text()
        random = random[random.index('static UINT64 n24_random('):]
        source = ('#include <stdint.h>\n#include <stdio.h>\ntypedef unsigned UINT; typedef uint64_t UINT64; typedef int DXGI_FORMAT;\n' +
                  ''.join(f'enum {{ {n} = {i} }};\n' for i, n in enumerate(sorted(set(re.findall(r'DXGI_FORMAT_\w+', text))), 1)) +
                  random[:random.index('\n}\n') + 3] + cut('enum { PJ_COLOR', '/* outputs') + '*/\n' + cut('typedef struct {\n    const char *name;', '} PjStep;') +
                  '\n' + cut('#define PJ_RGBA', '}};\n') + cut('static PjStep pj_step_of(', '\n}\n') + cut('static UINT64 pj_seed(', '\n}\n') +
                  """int main(void) {
  for (UINT i = 0; i < sizeof(pj_cases) / sizeof(pj_cases[0]); ++i) {
    const PjCase *c = &pj_cases[i];
    UINT64 state = pj_seed(c);
    UINT open = 0, view = 0, joins = 0, first = 9, cuts[2] = {0}, cleared = 0, opened = 0, stencil = 0;
    for (UINT n = 0; n < c->steps; ++n) {
      const PjStep s = pj_step_of(c, &state, n);
      const UINT v = s.views & ((1u << c->targets) - 1u);
      if (c->depth_reads && n % 3 == 0) open = 0; /* a barrier of the depth */
      /* a whole clear of the only attachment is asked for on the open pass (AgxD3d12OwnerClearRenderTarget) */
      if (s.kind == PJ_CLEAR) cleared += open == 2 && !(n & 1) && !c->depth;
      /* after a read the next pass loads depth, so its stencil clear shows in the receipt */
      if (s.kind == PJ_READ) opened = 1;
      else stencil += c->stencil && opened && n % PJ_BLOCK == 2;
      if (s.kind == PJ_CLEAR || s.kind == PJ_READ) { open = 0; continue; }
      if (s.kind >= PJ_DEPTH_SLOT) { cuts[s.kind - PJ_DEPTH_SLOT] += open == 2; open = 0; }
      /* two targets swap places in the tile unless both change (agx_win32_join_layout) */
      if (open && v != view) { if (c->targets == 1 || (v ^ view) == 3 && (!v || !view)) { ++joins; open = 2; } else open = 1; }
      if (!open) open = 1;
      view = v; if (first == 9) first = v;
    }
    printf("%s %u %u %u %u %u %u\\n", c->name, first, joins, cuts[0], cuts[1], cleared, stencil);
  }
}
""")
        steps = {line.split()[0]: [int(v) for v in line.split()[1:]] for line in self.run_c(source).splitlines()}
        self.assertEqual(tuple(steps), V.CASES)
        for name, (first, joins, slot, heap, cleared, stencil) in steps.items():
            with self.subTest(name):
                self.assertEqual(first != 0, name.endswith('-srgb'))
                self.assertGreater(joins, 0)
                self.assertEqual((slot, heap), (V.READ_CUTS // 2,) * 2 if name == 'depth-reads' else (0, 0))
                self.assertTrue(cleared or name != 'reads')
                self.assertEqual(stencil > 0, name == 'stencil-clears')

    def test_the_verdict_knows_every_case_of_the_probe(self):
        table = re.search(r'pj_cases\[\] = \{(.*?)\};\n', PROBE.read_text(), re.S)[1]
        self.assertEqual(tuple(re.findall(r'^\s*\{"([\w-]+)"', table, re.M)), V.CASES)


if __name__ == '__main__':
    unittest.main()
