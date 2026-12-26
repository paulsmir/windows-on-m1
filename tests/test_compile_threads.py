"""The shader compile of a pipeline runs outside the D3D12 owner's lock, on the compile workers, while other threads
compile too (APPLE_AGX_D3D12_ASYNC_PSO, arch: DESIGN-stutter A2 and A3).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Shared state in the translators, the projected Asahi compiler or our passes (a static counter, table or switch): code
bytes, register use or the slot map of a shader then depend on what another thread compiles, which shows as a wrong
picture once in many runs. Four threads compile captured vertex-to-compute shaders again and again and every result must
be what one thread gets; a second build under the thread sanitizer names a race even when it changed no result.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load
from test_d3d12_shared_load_cse import CAPS, ROOT_VIEWS
from test_partial_unroll import PIXEL, PIXEL_VIEWS

TESTS = ROOT / 'tests'
# a switch read from the environment once: every thread that finds it unread writes the same value in one store. A list of
# shader tags (APPLE_AGX_*_TAGS, bench runs only) takes more than one store: not together with the compile workers.
SAME_VALUE = re.compile(r'should_skip_nir\.list|agx_win32_\w+\.(on|enabled|mode|level|pinned|cost|target|pixel)|'
                        r'agx_compiler_debug|debug_get_option_\w+\.(value|initialized)')
# the fixture's own count, no reader in the driver
FIXTURE_ONLY = {'agx_win32_spec_hoisted'}


class CompileThreads(unittest.TestCase):
    def test_no_relaxed_once(self):
        """util_call_once* tests its flag with a relaxed read: on ARM64 the values read behind it may be older than
        the flag. ThreadSanitizer did not report it in 20 runs."""
        for path in ('scripts/native-asahi-latency-schedule.py', 'dxil/agx_dxil_to_nir.c'):
            text = (ROOT / 'drivers/apple-agx/mesa' / path).read_text()
            self.assertNotRegex(text, r'util_call_once(_data)?\(')

    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='compile-threads-')
        cls.addClassCleanup(cls.tmp.cleanup)
        if not (PIXEL and ROOT_VIEWS.exists() and CAPS.exists()):
            raise unittest.SkipTest('captured shaders not available')
        cls.args = []
        for folder, table, step in ((CAPS, ROOT_VIEWS, 4), (PIXEL, PIXEL_VIEWS, 2)):
            views = json.loads(table.read_text())['root_views']
            names = [n for n in sorted(views) if (folder / n).exists()]
            for name in names[::step]:
                cls.args += [str(folder / name), f'--root-views={views[name]}']

    def build(self, name, *flags):
        """tools/agx_shader_cost.py's build with the threaded main and these flags for every C source of ours."""
        out = Path(self.tmp.name) / name
        shim = out / 'bin'
        shim.mkdir(parents=True)
        for tool in ('clang', 'clang++'):
            real = subprocess.run(['which', tool], capture_output=True, text=True, check=True).stdout.strip()
            (shim / tool).write_text('#!/bin/bash\nargs=()\nfor a in "$@"; do\n'
                                     f'  [ "${{a##*/}}" = dxil_agx_cost_fixture.c ] && a="{TESTS}/compile_threads_fixture.c"\n'
                                     f'  args+=("$a")\ndone\nexec {real} {" ".join(flags)} -I "{TESTS}" "${{args[@]}}"\n')
            (shim / tool).chmod(0o755)
        saved = os.environ['PATH']
        os.environ['PATH'] = f'{shim}:{saved}'
        try:
            binary = load(ROOT / 'tools/agx_shader_cost.py', 'threads_shader_cost').build(out)
        finally:
            os.environ['PATH'] = saved
        if not binary:
            self.skipTest('host Mesa / dxil-spirv trees not available')
        return binary

    def test_threads_compile_what_one_thread_compiles(self):
        binary = self.build('plain', '-O1')
        run = subprocess.run([str(binary), 'warm', '4', *self.args], capture_output=True, text=True, timeout=100)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr[-3000:])
        shaders, size, wrong = map(int, re.search(r'shaders (\d+) bytes (\d+) wrong (\d+)', run.stdout).groups())
        self.assertEqual((shaders, wrong), (len(self.args) // 2, 0))
        self.assertGreater(size, 1000 * shaders)  # the code bytes are in the compared text

    def test_no_race_in_our_sources(self):
        binary = self.build('tsan', '-O1', '-g', '-fsanitize=thread')
        log = Path(self.tmp.name) / 'race'
        few = self.args[:12] + self.args[-12:]
        subprocess.run([str(binary), 'cold', '3', *few], capture_output=True, text=True, timeout=100,
                       env={**os.environ, 'TSAN_OPTIONS': f'log_path={log}:exitcode=0:history_size=4'})
        text = ''.join(p.read_text() for p in log.parent.glob('race.*'))
        reports = text.split('WARNING: ThreadSanitizer: data race')[1:]
        places = {(re.search(r"Location is global '([^']+)'", r) or re.search(r'#0 (\S+ \S+)', r))[1] for r in reports}
        self.assertEqual({p for p in places if not SAME_VALUE.fullmatch(p)} - FIXTURE_ONLY, set(), text[:4000])


if __name__ == '__main__':
    unittest.main()
