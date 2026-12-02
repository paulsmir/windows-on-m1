"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

B24 / P1 review (2026-12-02): whether GravityMark's presents reach the UMD marked for composition was read from a number no
receipt carried (the C2P note's "5 % OptimizeForComposition = 0" had no source). measure-d3d12-present now carries the
runtime's D3D12DDIARG_PRESENT_0001.OptimizeForComposition as its 10th word. Caught:
- the word is APPENDED: words 0-8 keep their meaning and order (parsers index w[4] = the back-buffer allocation, the C2PE
  ETW join's key, and the C66 surface words 6-8);
- the receipt length passed to AdmissionUmdDiagnostic is the array length (10), not a stale 9;
- the field is read from the DDI argument (NULL-safe), and no decision in Present depends on it (receipt-only).
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DDI = ROOT / "drivers" / "apple-agx" / "d3d12" / "agx_d3d12_ddi.cpp"


class PresentReceiptComposition(unittest.TestCase):
    def test_tenth_word_is_optimize_for_composition(self):
        s = DDI.read_text()
        i = s.index("static VOID APIENTRY Present(D3D12DDI_HCOMMANDLIST handle")
        body = s[i:s.index("\n}\n", i)]
        m = re.search(r"const UINT receipt\[\] = \{(.*?)\};\s*AdmissionUmdDiagnostic\(\"measure-d3d12-present\", reason \? hr : S_OK, receipt, (\d+)\);",
                      body, re.S)
        self.assertIsNotNone(m, "present receipt not found")
        words = [w.strip() for w in re.sub(r"/\*.*?\*/", "", m.group(1), flags=re.S).split(",")]
        self.assertEqual(len(words), 10)
        self.assertEqual(int(m.group(2)), len(words))
        self.assertEqual(words[0], "reason")
        self.assertEqual(words[4], "allocation")
        self.assertEqual(words[9], "arg && arg->OptimizeForComposition ? 1u : 0u")
        self.assertEqual(body.count("OptimizeForComposition"), 1, "receipt-only: no other use in Present")


if __name__ == "__main__":
    unittest.main()
