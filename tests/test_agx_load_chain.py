"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

tools/agx_load_chain.py counts, per device_load, the dependent operations between a loaded value and the load's address
(chain depth), the distinct operations on such paths (sites), and the loop body from a backward branch. Caught:
- a loaded vector (r4_r5_r6_r7) makes every component load-derived; a 16-bit half (r6h) is its 32-bit register;
- an operation with no load-derived source resets the register (not on a chain), get_sr / mov_imm never start one;
- the address is base pair + index only (the stored/loaded data register is not an address);
- applegpu prints absolute branch targets in UPPER-case hex (0x147A): a first version missed them and counted 14 loops in
  the traversal instead of 1;
- the Apple listing's preamble (before the first stop) is not part of the main program.
"""
import pathlib
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_load_chain as L  # noqa: E402

LISTING = """\
   0: 00 get_sr           r1, sr48 (thread_position_in_threadgroup.x)
   4: 00 device_load      0, i32, xyzw, r4_r5_r6_r7, u6_u7, r1, unsigned, lsl 2
   c: 00 wait             0
   e: 00 mov              r1l.cache, r6h
  12: 00 imadd            r3.cache, r1l, 228, 0
  1a: 00 iadd             r10, 193, r3.sx
  22: 00 device_load      1, i32, xyz, r16_r17_r18, u0_u1, r10, unsigned
  2a: 00 mov_imm          r10, 0
  2e: 00 device_load      0, i32, x, r20, u0_u1, r10, unsigned
  36: 00 iadd             r21, r16, 4
  3e: 00 device_load      0, i32, x, r22, u2_u3, r21, unsigned
  46: 00 jmp_exec_any     0x2E
"""


class LoadChain(unittest.TestCase):
    def test_depths_sites_and_loop(self):
        ins = L.parse(LISTING)
        loads, sites = L.analyze(ins)
        depths = [d for _, d, _ in loads]
        # 0x04 index from get_sr: None; 0x22 r10 <- iadd <- imadd <- mov <- r6h (loaded): 3; 0x2e r10 = mov_imm: None;
        # 0x3e r21 <- iadd <- r16 (loaded at 0x22): 1
        self.assertEqual(depths, [None, 3, None, 1])
        self.assertEqual(sorted(hex(ins[k][0]) for k in sites), ["0x12", "0x1a", "0x36", "0xe"])
        s = L.summary(ins, "t")
        self.assertEqual((s["loads"], s["dependent"], s["sum"], s["max"], s["sites"], s["loops"]), (4, 2, 4, 3, 4, 1))
        self.assertEqual((s["loop_loads"], s["loop_sum"]), (2, 1))   # 0x2e .. 0x46: loads at 0x2e and 0x3e

    def test_apple_preamble_is_skipped(self):
        text = "   0: 00 device_load      0, i32, x, r0, u2_u3, 1, signed\n   8: 00 stop\n" + LISTING
        self.assertEqual(len(L.parse(text, main_after_stop=True)), len(L.parse(LISTING)))


FORMS = """\
   0: 00 get_sr           r1, sr48 (thread_position_in_threadgroup.x)
   4: 00 device_load      0, i32, xy, r8_r9, u6_u7, r1, unsigned, lsl 2
   c: 00 device_load      0, i32, x, r4, u6_u7, r8, unsigned
  14: 00 device_load      0, i32, x, r5, u6_u7, r9, unsigned
  1c: 00 device_load      0, i32, xyzw, r12_r13_r14_r15, r8_r9, 48, signed, lsl 2
  24: 00 iadd             r1, r4, r5
  2c: 00 jmp_exec_any     0x4
  32: 00 device_load      0, i32, x, r6, u6_u7, r1, unsigned
"""


class Forms(unittest.TestCase):
    """MT site map: only loop-body loads; single-word loads (MT1 form) and GPR-pair base + immediate index (MT2 form) are
    told apart from uniform base + register index; words = components; a load after the loop is not in the map."""

    def test_forms(self):
        rows = L.forms(L.parse(FORMS))
        self.assertEqual([(hex(r["addr"]), r["base"], r["index"], r["words"], r["depth"]) for r in rows],
                         [("0x4", "U", "reg", 2, None), ("0xc", "U", "reg", 1, 0), ("0x14", "U", "reg", 1, 0),
                          ("0x1c", "R", "imm", 4, 0)])
        s = L.form_summary(rows)
        self.assertEqual((s["loads"], s["words"], s["single_word"], s["gpr_imm"], s["depth_sum"]), (4, 8, 2, 1, 0))
        self.assertEqual(s["forms"], {"R+imm xyzw": 1, "U+reg x": 2, "U+reg xy": 1})

    def test_real_traversal_counts(self):
        """m183 (Metal oracle) has 18 device loads in its loop (K48-CODE-OWNS-PLAN section 5); a table that used 17 was
        corrected. Skipped where the .local oracle listing is absent."""
        p = pathlib.Path("/Volumes/pwdev/public_windows/.local/metal-oracle/m183_e5c40.s")
        if not p.exists():
            self.skipTest("no oracle listing")
        s = L.form_summary(L.forms(L.parse(p.read_text(), main_after_stop=True)))
        self.assertEqual((s["loads"], s["words"], s["single_word"], s["gpr_imm"], s["depth_sum"]), (18, 61, 0, 3, 28))


if __name__ == "__main__":
    unittest.main()
