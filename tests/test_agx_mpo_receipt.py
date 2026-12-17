"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

tools/agx_mpo_receipt.py decodes Wom1MpoReceipt of package 3018 by fixed offsets. The test recompiles ADMISSION_MPO_RECEIPT
from git (render_admission.h + apple_agx_scanout.h at 2b8853a91, LONG = 32 bit) with the host C compiler and fails on ANY
size or offset difference from the tool's table (an embedded APPLE_AGX_SCANOUT_LAYER with u64 members pads the struct, so
offsets cannot be counted by hand). It also pins the P3 rule registered before data (>= 2 /s latest-wins arm, < 0.5 /s lead
arm, between INCONCLUSIVE) and the freshness gate (PublishWorkerRuns and Set3Calls must advance, else INVALID: a stale
receipt would read as 0 /s and fake a lead-arm reading), and decodes a REAL EXP3037 (package 3018) receipt.
"""
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_mpo_receipt as M  # noqa: E402

REAL = pathlib.Path("/Volumes/pwdev/public_windows/.local/experiments/EXP3037-c84/evidence/gate/kmd-receipts-gm3037poff-pre.txt")


def git_show(path):
    return subprocess.run(["git", "-C", str(ROOT), "show", f"{M.SOURCE_COMMIT}:{path}"], capture_output=True, text=True,
                          check=True).stdout


def blob(**fields):
    b = bytearray(M.SIZE)
    struct.pack_into("<i", b, M.OFFSETS["Version"], M.VERSION)
    struct.pack_into("<i", b, M.OFFSETS["Bytes"], M.SIZE)
    for k, v in fields.items():
        struct.pack_into("<i", b, M.OFFSETS[k], v)
    return bytes(b)


class Layout(unittest.TestCase):
    def test_offsets_equal_the_compiled_struct(self):
        cc = shutil.which("cc") or shutil.which("clang")
        if not cc:
            self.skipTest("no host C compiler")
        try:
            ra = git_show("drivers/apple-agx/render-admission/include/render_admission.h")
            sc = git_show("drivers/apple-agx/shared/include/apple_agx_scanout.h")
        except subprocess.CalledProcessError:
            self.skipTest("source commit not in this repository")
        a = ra.index("#define ADMISSION_MPO_RECEIPT_VERSION")
        b = ra.index("} ADMISSION_MPO_RECEIPT;") + len("} ADMISSION_MPO_RECEIPT;")
        body = ra[a:b]
        names = [x.strip().split("[")[0] for f in re.findall(r"volatile LONG ([^;]+);",
                 body[body.index("typedef struct _ADMISSION_MPO_RECEIPT"):]) for x in f.split(",")]
        self.assertEqual(sorted(names), sorted(M.OFFSETS), "field set changed")
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d)
            (p / "apple_agx_scanout.h").write_text(sc)
            (p / "o.c").write_text("#include <stdio.h>\n#include <stddef.h>\ntypedef int LONG;\n#include \"apple_agx_scanout.h\"\n"
                                   + body + "\nint main(void){printf(\"SIZE %zu\\n\",sizeof(ADMISSION_MPO_RECEIPT));\n"
                                   + "".join(f'printf("{n} %zu\\n",offsetof(ADMISSION_MPO_RECEIPT,{n}));\n' for n in names)
                                   + "return 0;}\n")
            subprocess.run([cc, "-std=c11", "-I", d, "-o", str(p / "o"), str(p / "o.c")], check=True)
            out = subprocess.run([str(p / "o")], capture_output=True, text=True, check=True).stdout.split("\n")
        got = dict(l.split() for l in out if l.strip())
        self.assertEqual(int(got.pop("SIZE")), M.SIZE)
        self.assertEqual({k: int(v) for k, v in got.items()}, M.OFFSETS)
        self.assertIn(f"#define ADMISSION_MPO_RECEIPT_VERSION {M.VERSION}u", body)

    def test_real_exp3037_receipt(self):
        if not REAL.exists():
            self.skipTest("EXP3037 evidence not on this host")
        d = M.decode(M.from_receipts(str(REAL)))
        self.assertEqual((d["Version"], d["Bytes"], d["Set3Calls"], d["PublishWorkerRuns"], d["HoldMerges"]),
                         (9, 1968, 34329, 812, 34329))
        self.assertEqual((d["H3SameLayerBusyL1"], d["HoldBusy"]), (0, 0))


class P3(unittest.TestCase):
    def test_thresholds_registered_before_data(self):
        a = blob(Set3Calls=100, PublishWorkerRuns=10)
        for busy, want in ((400, "LATEST_WINS_ARM"), (99, "LEAD_ARM"), (100, "INCONCLUSIVE"), (399, "INCONCLUSIVE")):
            r, f = M.p3(a, blob(Set3Calls=5000, PublishWorkerRuns=200, H3SameLayerBusyL1=busy), 200.0)
            self.assertEqual(r, want, f)            # 400/200 = 2.0 /s, 99/200 = 0.495, 100/200 = 0.5, 399/200 = 1.995

    def test_stale_receipt_is_invalid_not_lead(self):
        a = blob(Set3Calls=100, PublishWorkerRuns=10)
        self.assertEqual(M.p3(a, blob(Set3Calls=5000, PublishWorkerRuns=10), 200.0)[0], "INVALID")
        self.assertEqual(M.p3(a, blob(Set3Calls=100, PublishWorkerRuns=99), 200.0)[0], "INVALID")
        self.assertEqual(M.p3(a, None, 200.0)[0], "INVALID")
        self.assertEqual(M.p3(a, blob()[:100], 200.0)[0], "INVALID")
        self.assertEqual(M.p3(a, a, 0.0)[0], "INVALID")


if __name__ == "__main__":
    unittest.main()
