"""bcm_ref.py (Python port used by the proxy reference download) must agree with the C
common code: NVRAM image (bcm_nvram_build_image), download plan (bcm_dl_make_plan) and
EROM walk (bcm_bp_erom_scan, on the synthetic EROM of test_bcm_bp.c)."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
COMMON = ROOT / "drivers/wireless/common"
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import bcm_ref as r  # noqa: E402

NVRAM_SAMPLES = [
    b"# comment\nNVRAMRev=$Rev: 1 $\nsromrev=11\nboardrev=0x1600\n\nkey=val ue\r\nbad key=x\nnoeq\nlast=1",
    b"a=1\nb=2\n",                    # no boardrev -> default appended
    b"x=1#tail\ny=2\n",               # '#' inside a value ends the value in brcmfmac
]

C_NV = r'''
#include <stdio.h>
#include <stdlib.h>
#include "bcm_fw.h"
int main(int c, char **v){ FILE*f=fopen(v[1],"rb"); static char t[70000]; size_t n=fread(t,1,sizeof t,f);
 static uint8_t o[80000]; size_t ol=0; if (bcm_nvram_build_image(t,n,o,sizeof o,&ol)) return 3;
 fwrite(o,1,ol,stdout); return 0; }
'''


class BcmRef(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        exe = self.tmp / "nv"
        (self.tmp / "nv.c").write_text(C_NV)
        subprocess.run([os.environ.get("CC", "cc"), "-I", str(COMMON), str(self.tmp / "nv.c"),
                        str(COMMON / "bcm_fw.c"), "-o", str(exe)], check=True)
        self.exe = exe

    def c_image(self, text):
        p = self.tmp / "in.txt"
        p.write_bytes(text)
        return subprocess.run([str(self.exe), str(p)], capture_output=True, check=True).stdout

    def test_nvram_matches_c(self):
        for s in NVRAM_SAMPLES:
            self.assertEqual(r.nvram_image(s), self.c_image(s), s)

    def test_real_nvram_if_present(self):
        p = Path("/Volumes/pwdev/public_windows/.local/firmware/apple-bcm/20261115T114113Z/"
                 "apple-bcm-j313-20261115T112058Z/C-4378__s-B1/P-shikoku_M-RASP_V-u__m-6.1.txt")
        if not p.exists():
            self.skipTest("local firmware set not present")
        img = r.nvram_image(p.read_bytes())
        self.assertEqual(img, self.c_image(p.read_bytes()))
        self.assertEqual(len(img), 7636)
        self.assertEqual(img[-4:], (0xF88B0774).to_bytes(4, "little"))

    def test_macaddr_appended_like_brcmf_fw_add_macaddr(self):
        img = r.nvram_image(b"a=1\nmacaddr=00:00:00:00:00:01\nboardrev=0x1\n", mac=bytes([0x10, 0x20, 0x30, 0x40, 0x50, 0x6a]))
        body = img[:-4].rstrip(b"\0").split(b"\0")
        self.assertEqual(body, [b"a=1", b"boardrev=0x1", b"macaddr=10:20:30:40:50:6a"])
        words = int.from_bytes(img[-4:], "little") & 0xFFFF
        self.assertEqual(words * 4, len(img) - 4)

    def test_plan_matches_c_values(self):
        pl = r.dl_plan(0x352000, 0x1CE000, 0x800000, 1459156, 7636)
        self.assertEqual(pl["nvram_addr"], 0x51E22C)
        self.assertEqual(pl["seed_footer_addr"], 0x51E224)
        self.assertEqual(pl["seed_addr"], 0x51E124)
        self.assertEqual(pl["last_word"], 0x51FFFC)
        with self.assertRaises(ValueError):
            r.dl_plan(0x352000, 0x1CE000, 0x400000, 1459156, 7636)

    def test_erom_matches_c_synthetic(self):
        mem = {}
        def comp_a(p): return (0x4BF << 20) | (p << 8) | 1
        def comp_b(rev, nsw, nmw): return (rev << 24) | (nsw << 19) | (nmw << 14) | 1
        def addr(base, st, sz): return base | (st << 6) | (sz << 4) | 5
        d = [comp_a(0x800), comp_b(69, 0, 1), 3, addr(0x18000000, 0, 0), addr(0x18100000, 3, 0),
             comp_a(0x83C), comp_b(70, 0, 1), 3, addr(0x18003000, 0, 0), addr(0x18103000, 3, 0),
             comp_a(0x83E), comp_b(40, 0, 1), 3, addr(0, 0, 2) | 8, 0, addr(0x18002000, 0, 1), addr(0x18102000, 3, 0),
             comp_a(0x840), comp_b(7, 0, 0), addr(0x18010000, 0, 0), addr(0x18110000, 2, 0),
             comp_a(0x123), comp_b(1, 0, 0), 0xF]
        mem[0x18000000 + 0xFC] = 0x1803F000
        for i, w in enumerate(d):
            mem[0x1803F000 + 4 * i] = w
        cores = r.erom_scan(lambda a: mem.get(a, 0xFFFFFFFF), 0x18000000)
        got = [(c.id, c.rev, c.base, c.wrap) for c in cores]
        self.assertEqual(got, [(0x800, 69, 0x18000000, 0x18100000), (0x83C, 70, 0x18003000, 0x18103000),
                               (0x83E, 40, 0x18002000, 0x18102000), (0x840, 7, 0x18010000, 0x18110000)])


if __name__ == "__main__":
    unittest.main()
