"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B23 D1 admission probe (architect-approved scope): the probe must only open the adapter, create a device (LegacyMode 1 / 0) and
one context on node 0 with a well-formed Win32 context blob, record the statuses and destroy everything - no allocation, Render,
submit or retry - and must refuse a non-AGX adapter after printing it first (EXP3024). The blob must match the KMD's
ADMISSION_WIN32_CONTEXT_CREATE (magic, version, size, non-zero generation, zero reserved).
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/windows/one-shot/agx_d1_legacy_context_probe.c"
HDR = ROOT / "drivers/apple-agx/render-admission/include/render_win32_transport.h"


class D1Probe(unittest.TestCase):
    def setUp(self):
        self.s = SRC.read_text()

    def test_scope_is_create_and_destroy_only(self):
        calls = set(re.findall(r"\bD3DKMT([A-Za-z]+)\(", self.s))
        self.assertNotIn("for (;;)", self.s)
        self.assertEqual(calls, {"OpenAdapterFromLuid", "CreateDevice", "CreateContext", "DestroyContext", "DestroyDevice",
                                 "CloseAdapter"})
        for bad in ("Render", "Submit", "CreateAllocation", "Lock", "while (", "for (;;)"):
            self.assertNotIn(bad + ("" if bad.endswith("(") else "("), self.s.replace("D3DKMT_", ""), bad)

    def test_adapter_line_first_and_agx_only(self):
        main = self.s[self.s.index("int main(int argc, char **argv)"):]
        self.assertLess(main.index("find_agx"), main.index("variant("))
        self.assertLess(main.index("usage:"), main.index("find_agx"))       # no argument / wrong argument = refused
        self.assertEqual(main.count("variant("), 1)                          # one variant per run
        self.assertIn('puts("AGX adapter not found"); return 2;', main)
        self.assertIn("d.VendorId == AGX_VENDOR_ID", self.s)

    def test_holds_the_context_for_the_receipt_read(self):
        """EXP (bench, 2026-11-27): Wom1G3ContextInput is one registry value overwritten by every CreateContext; A then B
        back to back lost A's receipt. The probe now holds its context after a READY line for a stated delay."""
        self.assertIn("#define HOLD_MS 8000u", self.s)
        i = self.s.index("_READY legacy=")
        self.assertLess(i, self.s.index("Sleep(HOLD_MS)"))
        self.assertLess(self.s.index("Sleep(HOLD_MS)"), self.s.index("D3DKMTDestroyContext(&dc)"))
        self.assertIn("expect PrivDataSize=", self.s)

    def test_blob_matches_the_kmd_layout(self):
        h = HDR.read_text()
        self.assertIn("#define ADMISSION_WIN32_CONTEXT_MAGIC 0x43574157u", h)
        self.assertIn("#define ADMISSION_WIN32_CONTEXT_VERSION 1u", h)
        self.assertRegex(h, r"APPLE_AGX_U32 Magic;\s*APPLE_AGX_U16 Version;\s*APPLE_AGX_U16 Bytes;\s*APPLE_AGX_U32 Generation;\s*APPLE_AGX_U32 Reserved;")
        self.assertIn("#define WIN32_CONTEXT_MAGIC 0x43574157u", self.s)
        self.assertIn("{WIN32_CONTEXT_MAGIC, WIN32_CONTEXT_VERSION, (UINT16)sizeof(WIN32_CONTEXT_CREATE), 1u, 0u}", self.s)


if __name__ == "__main__":
    unittest.main()
