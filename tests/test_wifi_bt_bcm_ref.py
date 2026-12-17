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
 static uint8_t o[80000]; size_t ol=0; uint8_t m[6]; const uint8_t *mp=NULL;
 if (c>2){ for(int i=0;i<6;i++){ unsigned x; sscanf(v[2]+2*i,"%2x",&x); m[i]=(uint8_t)x; } mp=m; }
 if (bcm_nvram_build_image_mac(t,n,mp,o,sizeof o,&ol)) return 3;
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

    def c_image(self, text, mac=None):
        p = self.tmp / "in.txt"
        p.write_bytes(text)
        argv = [str(self.exe), str(p)] + ([mac.hex()] if mac else [])
        return subprocess.run(argv, capture_output=True, check=True).stdout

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

    def test_macaddr_matches_c(self):
        mac = bytes([0x02, 0x00, 0x5e, 0x10, 0xab, 0xcd])  # synthetic, locally administered
        for t in NVRAM_SAMPLES + [b"a=1\nmacaddr=00:00:00:00:00:01\nmacaddr2=x\n"]:
            self.assertEqual(r.nvram_image(t, mac=mac), self.c_image(t, mac), t)

    def test_real_nvram_with_mac_matches_exp2513_v6(self):
        """EXP2513 V6 (firmware up): token 0xF885077A, NVRAM at 0x51E214.  The token depends
        only on the length, so a synthetic MAC reproduces it."""
        p = Path("/Volumes/pwdev/public_windows/.local/firmware/apple-bcm/20261115T114113Z/"
                 "apple-bcm-j313-20261115T112058Z/C-4378__s-B1/P-shikoku_M-RASP_V-u__m-6.1.txt")
        if not p.exists():
            self.skipTest("local firmware set not present")
        mac = bytes([0x02, 0x00, 0x5e, 0x10, 0xab, 0xcd])
        img = self.c_image(p.read_bytes(), mac)
        self.assertEqual(img, r.nvram_image(p.read_bytes(), mac=mac))
        self.assertEqual(img[-4:], (0xF885077A).to_bytes(4, "little"))
        self.assertEqual(r.dl_plan(0x352000, 0x1CE000, 0x800000, 1459156, len(img))["nvram_addr"], 0x51E214)

    def test_redact_mac(self):
        mac = bytes([0x10, 0x20, 0x30, 0x40, 0x5a, 0x6b])
        b = b"z" * 3 + mac + b"macaddr=10:20:30:40:5a:6b|10:20:30:40:5A:6B" + mac
        out, n = r.redact_mac(b, mac)
        self.assertEqual(n, 4)
        self.assertEqual(out, b"z" * 3 + b"\0" * 6 + b"macaddr=xx:xx:xx:xx:xx:xx|xx:xx:xx:xx:xx:xx" + b"\0" * 6)
        self.assertEqual(r.redact_mac(b"11:22:33:44:55:66", mac), (b"11:22:33:44:55:66", 0))

    def test_decode_exp2513_v6_shared(self):
        """EXP2513 V6 shared area at 0x4E62A0 (first 0x74 bytes, addresses only)."""
        words = {0: 0x78810007, 20: 0x4C2FD8, 28: 0x2F4DC53, 32: 0x23F011A, 40: 0x4CF4B8,
                 44: 0x4CF4BC, 48: 0x4CEFD4, 80: 0x4C15A083, 108: 0x3}
        sh = r.decode_shared(lambda a: words.get(a - 0x4E62A0, 0), 0x4E62A0)
        self.assertEqual(sh["version"], 7)
        self.assertEqual(sh["flag_names"], ["DMA_INDEX", "TIMESTAMP_DB0", "HOSTRDY_DB1", "NO_OOB_DW", "INBAND_DS"])
        self.assertEqual(sh["dma_idx_sz"], 4)
        self.assertTrue(sh["mb_via_ctl"])
        self.assertEqual(sh["max_rxbufpost"], 0x23F)
        self.assertEqual(sh["ring_info_addr"], 0x4CEFD4)
        self.assertEqual(r.check_r4(sh, None, 0x800000), ["ring info not read"])
        ri = {"ringmem": 0x4CE000, "h2d_w_idx_ptr": 0x4CE100, "h2d_r_idx_ptr": 0x4CE140,
              "d2h_w_idx_ptr": 0x4CE180, "d2h_r_idx_ptr": 0x4CE1C0, "max_flowrings": 40,
              "max_submissionrings": 42, "max_completionrings": 3}
        self.assertEqual(r.check_r4(sh, ri, 0x800000), [])
        self.assertEqual(len(r.check_r4(sh, dict(ri, ringmem=0), 0x800000)), 1)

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
