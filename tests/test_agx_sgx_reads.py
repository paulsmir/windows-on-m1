"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

SGX-READS (path B 5b, receipt only): the KMD reads back arbitrary SGX offsets the bench lists (Wom1SgxReadOffsets) so a
register path B shows macOS writing can be compared on Windows the same day. A read in the wrong place is not harmless:
an OUTBOX read in the gfx-asc mailbox page pops the firmware's message FIFO, a read outside the window faults, and a read
of a powered-down block can hang. Contract: absent = off; every offset aligned / in the window / outside the mailbox page
or the whole list is refused; reads only while the KMD holds the GPU power; never a write; the snapshot rides in the 2-s
GP1 export (no MMIO there) and is taken once at power-on only (the firmware powers SGX down 20 ms after its last work: EXP2027); the code sits in the build that carries the other receipts.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BACKEND = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'


class SgxReads(unittest.TestCase):
    def test_contract(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/render-admission/include'),
                            str(ROOT / 'tests/agx_sgx_reads_test.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_kmd_wiring(self):
        text = BACKEND.read_text()
        # the accessor is called from the power-on only: never from the 2-s export or any idle path (EXP2027)
        uses = [m.start() for m in re.finditer(r'AdmissionSgxRead32\b', text)]
        decl = text.index('static unsigned int AdmissionSgxRead32(void *Context, unsigned int Offset);')
        defn = text.index('static unsigned int AdmissionSgxRead32(void *Context, unsigned int Offset) {')
        pon_at = text.index('static unsigned char AdmissionFirmwarePowerOn(')
        pon_end = text.index('\n}\n', pon_at)
        calls = [u for u in uses if not (decl <= u < decl + 100 or defn <= u < defn + 100)]
        self.assertTrue(calls)
        self.assertTrue(all(pon_at < u < pon_end for u in calls), 'AdmissionSgxRead32 used outside AdmissionFirmwarePowerOn')
        self.assertIn('L"Wom1SgxReadOffsets"', text)
        self.assertIn('RtlInitUnicodeString(&name, L"Wom1SgxReads");', text)
        reader = text[text.index('static unsigned int AdmissionSgxRead32(void *Context, unsigned int Offset) {'):]
        reader = reader[:reader.index('\n}\n')]
        self.assertIn('READ_REGISTER_ULONG', reader)
        self.assertNotIn('WRITE_REGISTER', reader)
        # the power-on snapshot follows the pre-ASC poke and the Powered flag, inside the receipts build
        pon = text[text.index('static unsigned char AdmissionFirmwarePowerOn('):]
        pon = pon[:pon.index('\n}\n')]
        self.assertLess(pon.index('ADMISSION_PLATFORM_SGX_PRE_ASC_VALUE'), pon.index('AdmissionSgxReadsRecord('))
        self.assertLess(pon.index('runtime->Powered = TRUE;'), pon.index('AdmissionSgxReadsRecord('))
        self.assertIn('#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)\n  /* SGX-READS entry kind 0', pon)
        # configured before the firmware provider starts, next to the other registry levers
        self.assertLess(text.index('L"Wom1PowerModel", &on'), text.index('L"Wom1SgxReadOffsets", offsets'))


if __name__ == '__main__':
    unittest.main()
