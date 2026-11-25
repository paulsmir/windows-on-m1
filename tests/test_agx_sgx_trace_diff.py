"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Path B compares macOS's SGX MMIO writes with ours; a candidate missed or invented by the diff becomes a wrong hardware
experiment. On a synthetic trace in exactly the SGXRec / sgxsnap line format the diff must report: an offset only macOS
writes (with its write count, first time and every distinct value), an equal write, a masked RMW compared only under our
mask (the ASC RUN bit), a value difference, an offset only we write, mailbox traffic excluded, macOS's first-write order,
and a read-back that changed after the last write - and use the trace's own SGXWIN table when present. Our list must stay
the source-read one (window 0 = 0x204000000, the pre-ASC poke, the ASC run bit).
"""
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / 'tools/agx_sgx_trace_diff.py'
OURS = ROOT / 'tools/agx_sgx_ours.json'

TRACE = """\
[cpu0] MARK sgx_on
SGXW t=1.000100 [cpu0][0xfffffe0008c00000] win0 +0x2400044 = 0x10 w4
SGXW t=1.000200 [cpu1][0xfffffe0008c00004] win0 +0x1500010 = 0x3 w4
SGXW t=1.000300 [cpu1][0xfffffe0008c00008] win0 +0xd14000 = 0x70001 w4
SGXW t=1.000400 [cpu0][0xfffffe0008c0000c] win0 +0x2408800 = 0x1234 w8
SGXW t=1.000500 [cpu0][0xfffffe0008c0000c] win0 +0x2408808 = 0x5 w8
SGXW t=1.000600 [cpu0][0xfffffe0008c00010] win0 +0x1500010 = 0x7 w4
SGXW t=1.000700 [cpu0][0xfffffe0008c00014] win0 +0x17920 = 0x1 w4
SGXW t=2.500000 [cpu0][0xfffffe0008c00018] win1 +0x40 = 0xff w4
SGXR idle win0+0x1500010=0x7 win0+0x17920=0x0 win1+0x40=0xff
SGXR load win0+0x1500010=0x7 win0+0x17920=0x0
"""


class SgxTraceDiff(unittest.TestCase):
    def run_tool(self, trace, *args):
        with tempfile.TemporaryDirectory() as d:
            log = Path(d) / 'hv.log'; log.write_text(trace)
            return subprocess.run([sys.executable, '-I', str(TOOL), str(log), *args], check=True, capture_output=True,
                                  text=True).stdout

    def test_ours_is_the_source_read_list(self):
        ours = json.loads(OURS.read_text())
        self.assertEqual(ours['windows']['0']['base'], '0x204000000')
        writes = [(w['offset'], w['value'], w.get('mask'), w['class']) for w in ours['writes']]
        self.assertEqual(writes[0], ('0xd14000', '0x70001', None, 'config'))
        self.assertEqual(writes[1], ('0x2400044', '0x10', '0x10', 'asc-run'))
        self.assertEqual({w[3] for w in writes[2:]}, {'mailbox'})

    def test_synthetic_trace(self):
        out = self.run_tool(TRACE, '--win', '1=0x23b000000:0x1000')
        self.assertIn('SGXDIFF_MACOS_ONLY 0x205500010 win0+0x1500010 n=2 first_t=1.000200 first=0x3 last=0x7 values=0x3,0x7', out)
        self.assertIn('SGXDIFF_MACOS_ONLY 0x204017920 win0+0x17920 n=1', out)
        self.assertIn('SGXDIFF_MACOS_ONLY 0x23b000040 win1+0x40 n=1', out)
        self.assertIn('SGXDIFF_SAME 0x204d14000 win0+0xd14000', out)
        self.assertIn('SGXDIFF_SAME 0x206400044 win0+0x2400044 n=1 first_t=1.000100 first=0x10 last=0x10 ours=0x10 mask=0x10', out)
        self.assertIn('SGXDIFF_MAILBOX macos=2', out)
        self.assertNotIn('win0+0x2408800 n=', out)
        self.assertIn('SGXDIFF_ORDER 1:win0+0x2400044:ours_t=2 2:win0+0x1500010 3:win0+0xd14000:ours_t=1 4:win0+0x17920 5:win1+0x40', out)
        self.assertIn('SGXDIFF_SNAPSHOT 0x204017920 win0+0x17920 idle=0x0 load=0x0 CHANGED_SINCE_WRITE(last_write=0x1)', out)
        self.assertIn('SGXDIFF_SNAPSHOT 0x205500010 win0+0x1500010 idle=0x7 load=0x7\n', out)
        self.assertIn('SGXDIFF_SUMMARY macos_offsets=5 macos_only=3 value_diff=0 ours_only=0 same=2 mailbox_writes=2 snapshots=3', out)

    def test_value_difference_mask_and_ours_only(self):
        # the ASC RMW keeps other CPU_CONTROL bits: only the RUN bit is compared; the poke value differs; ours-only when
        # macOS never writes the pre-ASC register
        t = TRACE.replace('win0 +0x2400044 = 0x10', 'win0 +0x2400044 = 0x11').replace('win0 +0xd14000 = 0x70001', 'win0 +0xd14000 = 0x70003')
        out = self.run_tool(t)
        self.assertIn('SGXDIFF_SAME 0x206400044 win0+0x2400044 n=1 first_t=1.000100 first=0x11 last=0x11 ours=0x10 mask=0x10', out)
        self.assertIn('SGXDIFF_VALUE 0x204d14000 win0+0xd14000 n=1 first_t=1.000300 first=0x70003 last=0x70003 macos_last=0x70003 ours=0x70001', out)
        out = self.run_tool('\n'.join(l for l in TRACE.splitlines() if '+0xd14000' not in l) + '\n')
        self.assertIn('SGXDIFF_OURS_ONLY 0x204d14000 win0+0xd14000 ours=0x70001 t=1', out)

    def test_trace_window_table_wins(self):
        out = self.run_tool('SGXWIN 0 0x204000000 0x4000000\nSGXWIN 1 0x23b700000 0x4000\n' + TRACE)
        self.assertIn('SGXDIFF_WINDOWS (trace SGXWIN) win0=0x204000000+0x4000000 win1=0x23b700000+0x4000', out)
        self.assertIn('SGXDIFF_MACOS_ONLY 0x23b700040 win1+0x40', out)


if __name__ == '__main__':
    unittest.main()
