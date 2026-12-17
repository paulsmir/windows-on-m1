"""Wom1MpoReceipt / Wom1MpoTiming decoder (tools/decode_mpo_receipt.py).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The taskbar desktop-switch leg (TASKBAR-VDSWITCH-2026-12-17) reads MPO counter
deltas and the HOLD-2 timing ring. A decoder whose offsets drift from the KMD
struct would report wrong Busy/Swap/H3 counts. The decoder parses the header
at run time; this test compiles the real header and compares every scalar
offset the decoder computes with offsetof(), then decodes real EXP3193
receipts (p2-pre/p2-post, 3079) and a synthetic timing ring with known gaps.
"""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import decode_mpo_receipt as dec  # noqa: E402

RENDER = ROOT / "drivers/apple-agx/render-admission"
SHARED = ROOT / "drivers/apple-agx/shared"
FIX = ROOT / "tests/fixtures"

PRELUDE = r"""
#include <stddef.h>
#include <stdio.h>
typedef int LONG; typedef unsigned int ULONG; typedef long long LONGLONG;
typedef unsigned long long ULONGLONG; typedef unsigned char UCHAR;
#include "apple_agx_scanout.h"
"""


def struct_source(name):
    text = dec.HEADER.read_text()
    start = text.index("typedef struct _%s {" % name)
    end = text.index("} %s;" % name, start) + len("} %s;" % name)
    return text[start:end]


class DecodeMpoReceipt(unittest.TestCase):
    def test_offsets_match_c(self):
        layout = dec.Layout()
        leaves = layout.offsets("ADMISSION_MPO_RECEIPT")
        text = dec.HEADER.read_text()
        defines = "\n".join(line for line in text.splitlines()
                            if line.startswith("#define ADMISSION_MPO_"))
        body = PRELUDE + defines + "\n" + "\n".join(
            struct_source(n) for n in ("ADMISSION_MPO_CLIP_ROW", "ADMISSION_MPO_CLIP_SAMPLE",
                                       "ADMISSION_MPO_RECEIPT"))
        body += "\nint main(void){\n"
        body += 'printf("%zu\\n", sizeof(ADMISSION_MPO_RECEIPT));\n'
        for label, _, _ in leaves:
            body += 'printf("%%zu\\n", offsetof(ADMISSION_MPO_RECEIPT, %s));\n' % label
        body += "return 0;}\n"
        with tempfile.TemporaryDirectory(prefix="mpo-layout-") as path:
            tmp = Path(path)
            (tmp / "l.c").write_text(body)
            built = subprocess.run(["clang", "-std=c11", "-w", "-I", str(SHARED / "include"),
                                    str(tmp / "l.c"), "-o", str(tmp / "l")],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-3000:])
            out = subprocess.run([str(tmp / "l")], capture_output=True, text=True).stdout.split()
        self.assertEqual(int(out[0]), layout.size("ADMISSION_MPO_RECEIPT"))
        mismatched = [(label, at, int(c)) for (label, at, _), c in zip(leaves, out[1:])
                      if at != int(c)]
        self.assertEqual(mismatched, [])
        self.assertGreater(len(leaves), 400)

    def test_real_exp3193_receipts(self):
        pre = dec.read_values(FIX / "mpo_receipt_exp3193_p2pre.txt")
        post = dec.read_values(FIX / "mpo_receipt_exp3193_p2post.txt")
        a = dec.decode_receipt(post["Wom1MpoReceipt"])
        b = dec.decode_receipt(pre["Wom1MpoReceipt"])
        self.assertEqual((a["Version"], a["Bytes"]), (9, 1968))
        self.assertEqual(a["Effective"], 1)
        # Monotonic counters only grow across the Portal 2 leg.
        for key in ("Check3Calls", "Set3Calls", "H3TimerArms", "PublishWorkerRuns"):
            self.assertGreaterEqual(a[key], b[key], key)
        self.assertGreater(a["Set3Calls"], 0)
        timing = dec.decode_timing(post["Wom1MpoTiming"])
        self.assertEqual(timing["frequency"], 24000000)
        self.assertGreater(timing["entries"], 100)
        self.assertIn("latch", timing["kinds"])
        # A healthy 60 Hz desktop latches about every 16.7 ms.
        self.assertTrue(15.0 < timing["latch_gap_ms"]["p50"] < 18.5, timing["latch_gap_ms"])

    def test_synthetic_timing(self):
        freq = 24000000
        tick = freq // 1000
        entries = []
        qpc = 1000000
        # Latches at 0, 16.7, 33.4, 83.5 ms (one 50 ms gap), Set3 2 ms before each commit.
        for latch_ms in (0.0, 16.7, 33.4, 83.5):
            t = qpc + int(latch_ms * tick)
            entries.append((t - 4 * tick, 7, 1))        # set3-first
            entries.append((t - 2 * tick, 1, 4))        # commit-dpc
            entries.append((t, 9, 7))                   # latch
        data = struct.pack("<IiQ", 1, len(entries), freq)
        for t, pid, kind in entries:
            data += struct.pack("<QIBBBB", t, pid, kind, 0, 2, 3)
        data += b"\0" * (16 * (512 - len(entries)))
        timing = dec.decode_timing(data)
        self.assertEqual(timing["entries"], 12)
        self.assertEqual(timing["kinds"], {"set3-first": 4, "commit-dpc": 4, "latch": 4})
        gaps = timing["latch_gap_ms"]
        self.assertEqual((gaps["n"], gaps["over_17ms"], gaps["over_34ms"]), (3, 1, 1))
        self.assertAlmostEqual(gaps["max"], 50.1, places=1)
        self.assertAlmostEqual(timing["set3_to_commit_ms"]["p50"], 2.0, places=2)


if __name__ == "__main__":
    unittest.main()
