"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The K48 output gate verdict must accept the transplant's outputs only when they are ours up to append order:
byte-equal UAVs (PASS_EXACT), or equal counters, the same multiset of (slot, record) items and every other byte
equal (PASS_SORTED). A differing record, slot pairing, counter or any byte outside the appended ranges is FAIL;
no appended item is INCONCLUSIVE (the gate proved nothing). The file layout matches agx_d3d12_k48_gate.h.
"""
import io
import pathlib
import random
import struct
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_k48_gate as g  # noqa: E402

CB = [64, 0, 0, 0, 10, 0, 20, 0, 0, 0, 0, 0, 30]     # capacity 64, records at vec4 10, slots at word 20, counter 85


def build(order_c=None, n=6, tamper=None, before=3):
    rng = random.Random(1)
    rec_buf = bytearray(16 * (10 + 9 * 64))
    slot_buf = bytearray(4 * (20 + 64))
    ctr_buf = bytearray(4 * 100)
    for b in (rec_buf, slot_buf):
        b[:] = bytes(rng.randrange(256) for _ in range(len(b)))
    struct.pack_into("<I", ctr_buf, 4 * 85, before)
    A = [bytes(rec_buf), bytes(slot_buf), bytes(ctr_buf)]
    items = [(struct.pack("<I", 1000 + i), bytes(rng.randrange(256) for _ in range(144))) for i in range(n)]

    def run(order):
        r, s, c = bytearray(A[0]), bytearray(A[1]), bytearray(A[2])
        for k, i in enumerate(order):
            idx = before + k
            s[4 * (20 + idx):4 * (21 + idx)] = items[i][0]
            r[16 * (10 + 9 * idx):16 * (10 + 9 * idx) + 144] = items[i][1]
        struct.pack_into("<I", c, 4 * 85, before + len(order))
        return [bytes(r), bytes(s), bytes(c)]
    B = run(list(range(n)))
    C = run(order_c if order_c is not None else list(range(n)))
    if tamper:
        slot_i, off = tamper
        C[slot_i] = C[slot_i][:off] + bytes([C[slot_i][off] ^ 1]) + C[slot_i][off + 1:]
    regions = [(0, s, [A[s], B[s], C[s]]) for s in range(3)]
    regions.append((1, 1, [struct.pack(f"<{len(CB)}I", *CB) + bytes(64)]))
    regions.append((1, 0, [bytes(912 * 4)]))
    blob = struct.pack("<4I", 0x4734384B, 1, len(regions), 0x97efffb3)
    for kind, slot, sets in regions:
        blob += struct.pack("<4I", kind, slot, len(sets), len(sets[0])) + b"".join(sets)
    d = pathlib.Path(tempfile.mkdtemp())
    (d / "k48gate.bin").write_bytes(blob)
    return str(d / "k48gate.bin")


class Verdict(unittest.TestCase):
    def v(self, path):
        out = io.StringIO()
        return g.verdict(path, out=out), out.getvalue()

    def test_exact(self):
        self.assertEqual(self.v(build())[0], "PASS_EXACT")

    def test_sorted(self):
        r, o = self.v(build(order_c=[5, 3, 1, 0, 2, 4]))
        self.assertEqual(r, "PASS_SORTED", o)
        self.assertIn("K48_GATE_ITEMS slot 2 before 3 ours 9 transplant 9", o)

    def test_record_differs(self):
        off = 16 * (10 + 9 * 4) + 7
        self.assertEqual(self.v(build(order_c=[1, 0, 2, 3, 4, 5], tamper=(0, off)))[0], "FAIL")

    def test_byte_outside_append_ranges(self):
        self.assertEqual(self.v(build(order_c=[1, 0, 2, 3, 4, 5], tamper=(1, 3)))[0], "FAIL")
        self.assertEqual(self.v(build(tamper=(0, 5)))[0], "FAIL")

    def test_counter_differs(self):
        self.assertEqual(self.v(build(tamper=(2, 4 * 85)))[0], "FAIL")

    def test_nothing_appended(self):
        self.assertEqual(self.v(build(n=0))[0], "INCONCLUSIVE")


if __name__ == "__main__":
    unittest.main()
