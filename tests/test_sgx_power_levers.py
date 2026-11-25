"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Path-B levers C2 / C3 (PATHB2-EXP2915.md): a lever that writes macOS's SGX power-on tunables in another order or with
another value than the EXP2915 trace, an Asahi subset that drifts from upstream m1n1's t8103_agx_entry, a write placed
before the GFX power-on or after the firmware start, a wake poke outside the doorbell path, or a default that is not
absent would each turn a one-variable experiment into an unknown one.
"""
import csv
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / 'drivers/apple-agx/shared'
KMD = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'
TSV = Path('/Volumes/pwdev/public_windows/.local/experiments/m1n1-macos-hv/pathb2-sgx-1578/c2c3-sgx-writes.tsv')
UPSTREAM = [ROOT / 'm1n1_windows/src/tunables_static.c',
            Path('/Users/pavel/pwdev-offload/m1n1-upstream-20261121/src/tunables_static.c')]


def table(src, name):
    """The brace-initialised entries of the named C array, as integer tuples."""
    body = src[src.index(name):]
    body = body[body.index('{', body.index('=')) + 1:body.index('};')]
    return [tuple(int(v.rstrip('u'), 16) for v in re.findall(r'0x[0-9a-fA-F]+u?', e))
            for e in re.findall(r'\{([^{}]+)\}', body)]


class SgxPowerLevers(unittest.TestCase):
    def test_c_semantics(self):
        with tempfile.TemporaryDirectory(prefix='sgx-levers-') as d:
            exe = Path(d) / 't'
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wconversion',
                            '-fsanitize=address,undefined', '-I', str(SHARED / 'include'),
                            str(ROOT / 'tests/apple_agx_sgx_power_levers_test.c'),
                            str(SHARED / 'src/apple_agx_sgx_power_levers.c'), '-o', str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True, text=True, timeout=30).stdout
            self.assertIn('SGX_LEVERS_OK', out)

    def test_macos_table_is_the_trace(self):
        src = (SHARED / 'src/apple_agx_sgx_power_levers.c').read_text()
        ours = table(src, 'AppleAgxSgxMacosPowerOn[')
        self.assertEqual(len(ours), 50)
        if not TSV.exists():
            self.skipTest('EXP2915 extract not on this host (the header pins its sha256)')
        with TSV.open() as f:
            rows = [r for r in csv.DictReader(f, delimiter='\t') if r['cls'] == 'tunable' and float(r['t']) < 2.0]
        trace = [(int(r['win_off'].split('+')[1], 16), int(r['value'], 16)) for r in rows]
        self.assertEqual(ours, trace)

    def test_asahi_table_is_upstream(self):
        src = (SHARED / 'src/apple_agx_sgx_power_levers.c').read_text()
        ours = [(o - 0x1000000, c, s) for o, c, s in table(src, 'AppleAgxSgxAsahiPowerOn[')]
        for path in UPSTREAM:
            if path.exists():
                up = path.read_text()
                up = up[up.index('struct entry t8103_agx_entry[]'):]
                up = up[:up.index('};')]
                entries = [tuple(int(v, 16) for v in m) for m in
                           re.findall(r'\{(0x[0-9a-f]+), (0x[0-9a-f]+), (0x[0-9a-f]+)\}', up)]
                self.assertEqual(ours, entries)
                return
        self.skipTest('no m1n1 tunables_static.c on this host')

    def test_kmd_placement_and_defaults(self):
        kmd = KMD.read_text()
        on = kmd[kmd.index('static unsigned char AdmissionFirmwarePowerOn('):]
        on = on[:on.index('\n}\n')]
        a, t, p = on.index('acquired = AppleAgxPowerAcquire(&io)'), on.index('AppleAgxSgxApplyPowerOnTunables('), \
            on.index('ADMISSION_PLATFORM_SGX_PRE_ASC_VALUE);')
        self.assertLess(a, t)          # after the GFX power-on
        self.assertLess(t, p)          # before the +0xd14000 poke, i.e. before the ASC/firmware start
        self.assertIn('if (runtime->SgxTunablesMode != APPLE_AGX_SGX_TUNABLES_OFF) {', on)
        db = kmd[kmd.index('static APPLE_AGX_BACKEND_BOOL AdmissionTransportDoorbell('):]
        db = db[:db.index('\n}\n')]
        self.assertLess(db.index('AppleAgxSgxWakePokeDue('), db.index('AppleAgxAscSend('))
        self.assertIn('if (runtime->SgxWakePokeMs != 0u && runtime->Powered && runtime->SgxBase != NULL) {', db)
        self.assertIn('runtime->SgxTunablesMode = APPLE_AGX_SGX_TUNABLES_OFF;\n    if (AdmissionPlatformDwordValue(Context, '
                      'L"Wom1SgxTunables", &lever) &&\n        (lever == APPLE_AGX_SGX_TUNABLES_MACOS || lever == '
                      'APPLE_AGX_SGX_TUNABLES_ASAHI))', kmd)
        self.assertIn('runtime->SgxWakePokeMs = 0u;\n    if (AdmissionPlatformDwordValue(Context, L"Wom1SgxWakePokeMs", '
                      '&lever) &&\n        lever >= 1u && lever <= APPLE_AGX_SGX_WAKE_POKE_MAX_MS)', kmd)
        # the L-C2 SGX accessors are handed to the tunables only from the power-on (the SGX MMIO invariant of
        # test_g4_post_resume_no_sgx_mmio lists them as owners on that condition)
        for accessor in ('AdmissionSgxLeverRead32', 'AdmissionSgxLeverWrite32'):
            uses = [m.start() for m in re.finditer(accessor + r'\b', kmd)]
            self.assertEqual(len(uses), 2, accessor)                     # the definition and the one call
            self.assertIn(accessor, on)
        self.assertIn('APPLE_AGX_SGX_WAKE_POKE_OFFSET),', db)            # the poke writes only +0xd14000
        project = (ROOT / 'drivers/apple-agx/render-admission/AppleAgxRenderAdmission.vcxproj').read_text()
        self.assertIn('..\\shared\\src\\apple_agx_sgx_power_levers.c', project)


if __name__ == '__main__':
    unittest.main()
