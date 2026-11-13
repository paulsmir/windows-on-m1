"""C1: panel brightness through DxgkDdiQueryInterface (design
investigation/analysis/COMPLETENESS-C1-brightness.md).

WHAT REAL BUG OR INVARIANT THESE TESTS CATCH: an interface handed to
dxgkrnl by accident (step 1 refuses everything), and a QueryInterface
request that reaches the miniport without being recorded in the receipt
the step-1 hardware check reads.
"""
from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"


def function_body(source: str, name: str) -> str:
    match = re.search(rf"\b{name}\s*\([^;]*?\)\s*\{{", source, re.S)
    if match is None:
        raise AssertionError(f"function {name} was not found")
    start = match.end()
    depth = 1
    index = start
    while index < len(source) and depth:
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
        index += 1
    if depth:
        raise AssertionError(f"function {name} has an unterminated body")
    return source[start:index - 1]


class QueryInterfaceReceiptTests(unittest.TestCase):
    def setUp(self):
        self.callbacks = (RENDER / "src" / "callbacks.c").read_text()
        self.receipts = (RENDER / "src" / "receipts.c").read_text()
        self.header = (RENDER / "include" / "render_admission.h").read_text()

    def test_every_request_is_recorded_with_the_answered_status(self):
        body = function_body(self.callbacks, "AdmissionDdiQueryInterface")
        self.assertIn("AdmissionRecordQueryInterface(", body)
        self.assertNotIn("FAIL2(AdmissionDdiQueryInterface", self.callbacks)
        record = function_body(self.receipts, "AdmissionRecordQueryInterface")
        # Counted before any early return; GUID copied only when present.
        self.assertLess(record.index("InterlockedIncrement(&receipt->Calls)"),
                        record.index("KeGetCurrentIrql() != PASSIVE_LEVEL"))
        self.assertIn("Query->InterfaceType != NULL", record)
        self.assertIn('L"Wom1QueryInterface"', record)
        self.assertIn("C_ASSERT(sizeof(ADMISSION_QUERY_INTERFACE_RECEIPT) == 536)",
                      self.receipts)
        self.assertIn("ADMISSION_QUERY_INTERFACE_RECEIPT QueryInterfaceReceipt;",
                      self.header)

    def test_step1_refuses_every_interface(self):
        body = function_body(self.callbacks, "AdmissionDdiQueryInterface")
        self.assertEqual(body.count("return STATUS_NOT_SUPPORTED;"), 1)
        self.assertNotIn("STATUS_SUCCESS", body)
        self.assertNotIn("->Interface", body)


if __name__ == "__main__":
    unittest.main()
