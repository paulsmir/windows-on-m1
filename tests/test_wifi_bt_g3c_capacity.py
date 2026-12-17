"""G3c DMA window: every shared table or resource it adds to, with remaining capacity.

Rule after EXP2456: a new m1n1 flag must show offline that its path fits next to all
bench owners.  G3c touches the IRQ route table (adds nothing), the port-0 RID2SID
table, the dart-apcie0 stream set, the m1n1 heap below the guest ceiling (DART
tables), and the wireless proxy-op block.  The window itself must stay inside the
DART's and the ADT's IOVA range and away from addresses the port claims first.
"""
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/wifi_bt"))
import g3c_dma_plan as g  # noqa: E402

M1N1 = ROOT / ".local/m1n1-wt-wifi/src"
MACHINE, LAYOUT = g.load("j313")
P = g.plan(MACHINE, LAYOUT)
# DART tables come from the m1n1 heap, which panics when it crosses the guest
# ceiling; the G3c preflight refuses below this headroom (worst case + margin).
HEAP_BUDGET = 2 << 20


class G3cCapacity(unittest.TestCase):
    def test_window_is_the_low_dram_window_identity(self):
        self.assertEqual(P.window_iova, int(LAYOUT["low_mem_ipa"], 16))
        self.assertEqual(P.window_size, int(LAYOUT["low_mem_size"], 16))
        self.assertEqual(P.window_pa, int(LAYOUT["low_mem_pa"], 16))
        self.assertLess(P.window_iova + P.window_size, 1 << 32)

    def test_dart_tables_fit_the_heap_budget(self):
        self.assertEqual(P.l2_tables, 32)          # 1023 MiB / 32 MiB per L2, rounded per L1 slot
        self.assertEqual(P.table_bytes, 36 * 0x4000)
        self.assertLessEqual(P.table_bytes_worst, HEAP_BUDGET)

    def test_rid2sid_two_of_sixtyfour(self):
        self.assertEqual([r for r, _ in P.rid2sid], [0x100, 0x101])
        self.assertEqual([v for _, v in P.rid2sid], [0x80010100, 0x80010101])
        self.assertEqual(MACHINE["pcie"]["rid2sid_entries"] - len(P.rid2sid), 62)

    def test_one_stream_of_sixteen(self):
        self.assertEqual(P.sid, 1)
        self.assertLess(P.sid, MACHINE["dart"]["max_sid_count"])

    def test_rejects_overlap_and_range_errors(self):
        bad = dict(LAYOUT, low_mem_ipa="0xbff00000", low_mem_size="0x200000")
        with self.assertRaises(ValueError):
            g.plan(MACHINE, bad)
        bad = dict(LAYOUT, low_mem_ipa="0x0", low_mem_size="0x100000")   # below ADT vm-base
        with self.assertRaises(ValueError):
            g.plan(MACHINE, bad)
        bad = dict(LAYOUT, low_mem_size="0x3ff01000")                      # not 16 KiB aligned
        with self.assertRaises(ValueError):
            g.plan(MACHINE, bad)

    @unittest.skipUnless(M1N1.is_dir(), "m1n1 worktree not present")
    def test_irq_route_table_unchanged_and_full_but_not_over(self):
        text = (M1N1 / "hv_irq_routes.h").read_text()
        cap = re.search(r"#define HV_IRQ_DYNAMIC_ROUTE_CAPACITY\s*\\?\s*\(([^)]*)\)", text, re.S)
        self.assertIsNotNone(cap)
        owners = [o.strip() for o in cap.group(1).replace("\\", " ").split("+")]
        # the DART fault line (AIC 696) is not an owner: m1n1 polls DART_ERROR instead
        self.assertEqual(P.irq_routes_added, 0)
        self.assertNotIn("696", text)
        self.assertEqual(len(owners), 4, owners)

    @unittest.skipUnless(M1N1.is_dir(), "m1n1 worktree not present")
    def test_next_wireless_proxy_op_is_free(self):
        text = (M1N1 / "proxy.h").read_text()
        self.assertIn("0xc42", text)
        self.assertNotIn("0xc43", text)


if __name__ == "__main__":
    unittest.main()
