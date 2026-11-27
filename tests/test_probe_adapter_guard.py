"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3024: the B21 probes ran on a guest where AGX was not bound. RBBW (D3D12 probe) refused ("AGX adapter not found"), but
STAGERB (D3D11 FL11.1 probe) picked the first hardware adapter, ran on the default non-AGX adapter and reported a ratio of
about 1.0, which reads like "no defect". Both probes must select only the AGX adapter (VendorId 0x4c505041), print the
adapter in their first output line, and refuse (rc 2, "AGX adapter not found") without it.
"""
import pathlib
import re
import unittest

ICD = pathlib.Path(__file__).resolve().parents[1] / "drivers/apple-agx/windows/icd"


def func(src, name):
    i = src.index(name)
    j = src.index("\n}\n", i)
    return src[i:j]


class ProbeAdapterGuard(unittest.TestCase):
    def test_d3d11_probe_selects_only_agx(self):
        s = (ICD / "agx_d3d11_fl111_probe.c").read_text()
        body = func(s, "static IDXGIAdapter1 *hardware_adapter(void)")
        self.assertIn("VendorId == AGX_PROBE_VENDOR_ID", body)
        self.assertNotIn("DXGI_ADAPTER_FLAG_SOFTWARE", body)            # the EXP3024 "any hardware adapter" pick
        self.assertIn("#define AGX_PROBE_VENDOR_ID 0x4c505041u", s)

    def test_d3d11_probe_banner_first_and_refusal(self):
        s = (ICD / "agx_d3d11_fl111_probe.c").read_text()
        main = func(s, "int main(int argc, char **argv)")
        first = re.search(r"\{\s*int failures = 0;\s*(.*?);", main, re.S).group(1)
        self.assertIn("adapter_banner()", first)                         # before any step runs
        self.assertIn('puts("AGX adapter not found");\n    return 2;', main)
        banner = func(s, "static int adapter_banner(void)")
        self.assertIn("vendor=0x%04x device=0x%04x", banner)

    def test_d3d12_probe_banner_and_refusal(self):
        s = (ICD / "agx_d3d12_probe.c").read_text()
        i = s.index("desc.VendorId == 0x4c505041")
        self.assertIn("AGX_D3D12_ADAPTER [%u", s[i:i + 500])
        self.assertIn('printf("AGX_D3D12_ADAPTER agx=0\\n");\n    puts("AGX adapter not found");', s)


if __name__ == "__main__":
    unittest.main()
