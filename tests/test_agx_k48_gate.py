"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The K48 output gate verdict must accept the transplant's outputs only when they are ours up to append order:
byte-equal UAVs (PASS_EXACT), or equal counters, the same multiset of (slot, record) items and every other byte
equal (PASS_SORTED). A differing record, slot pairing, counter or any byte outside the appended ranges is FAIL;
no appended item is INCONCLUSIVE (the gate proved nothing). The file layout matches agx_d3d12_k48_gate.h.
EXP3007 (gate refused at its first region: a GM root UAV view spans the rest of a 128-256 MiB buffer, over the 96 MiB
cap): the windowed v2 file must give the same verdicts from only the windows agx_k48_gate_windows() computes (the
real header, compiled on the host), the windows must cover every k48 store site for n < capacity, and params read on
the CPU that differ from the CBV at dispatch must make the verdict INCONCLUSIVE.
"""
import io
import os
import shutil
import subprocess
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


WINDOWS_H = ROOT / "drivers/apple-agx/mesa/winsys/agx_d3d12_k48_gate_windows.h"
SLOT_OF = {0: 1, 1: 3, 2: 4}      # test buffers -> our UAV slots (records u1 = buffer(3), slots u3, counter u4)


def host_windows(cb, records, view):
    """agx_k48_gate_windows() from the real header, compiled with the host C compiler."""
    cc = shutil.which("cc") or shutil.which("clang")
    if not cc:
        raise unittest.SkipTest("no host C compiler")
    d = pathlib.Path(tempfile.mkdtemp())
    (d / "w.c").write_text(f'''#include <stdio.h>
#include <stdlib.h>
#include "{WINDOWS_H}"
int main(int c, char **v) {{
  unsigned cb[13]; unsigned long long lo[3], hi[3]; unsigned i, n;
  for (i = 0; i < 13; ++i) cb[i] = (unsigned)strtoul(v[1 + i], 0, 0);
  n = agx_k48_gate_windows(cb, atoi(v[14]), strtoull(v[15], 0, 0), lo, hi);
  for (i = 0; i < n; ++i) printf("%llu %llu\\n", lo[i], hi[i]);
  return 0;
}}
''')
    subprocess.run([cc, "-std=c99", "-Wall", "-Werror", "-o", str(d / "w"), str(d / "w.c")], check=True)
    r = subprocess.run([str(d / "w")] + [str(x) for x in cb] + [str(int(records)), str(view)], check=True,
                       capture_output=True, text=True)
    return [tuple(int(x) for x in line.split()) for line in r.stdout.splitlines()]


def build(order_c=None, n=6, tamper=None, before=3, windowed=False, cpu_cb=None):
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
    if windowed:
        regions = [(3, 1, [struct.pack(f"<{len(CB)}I", *(cpu_cb or CB))], 0)]
        for s in range(3):
            slot = SLOT_OF[s]
            for lo, hi in host_windows(CB, slot == 1, len(A[s])):
                regions.append((0, slot, [A[s][lo:hi], B[s][lo:hi], C[s][lo:hi]], lo))
    else:
        regions = [(0, s, [A[s], B[s], C[s]], 0) for s in range(3)]
    regions.append((1, 1, [struct.pack(f"<{len(CB)}I", *CB) + bytes(64)], 0))
    regions.append((1, 0, [bytes(912 * 4)], 0))
    ver = 2 if windowed else 1
    blob = struct.pack("<4I", 0x4734384B, ver, len(regions), 0x97efffb3)
    for kind, slot, sets, base in regions:
        blob += struct.pack("<4I", kind, slot, len(sets), len(sets[0]))
        if ver == 2:
            blob += struct.pack("<Q", base)
        blob += b"".join(sets)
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


class MissingFile(unittest.TestCase):
    def test_missing_empty_truncated_are_inconclusive(self):
        d = pathlib.Path(tempfile.mkdtemp())
        out = io.StringIO()
        self.assertEqual(g.verdict(str(d / "absent.bin"), out=out), "INCONCLUSIVE")
        (d / "empty.bin").write_bytes(b"")
        self.assertEqual(g.verdict(str(d / "empty.bin"), out=out), "INCONCLUSIVE")
        (d / "trunc.bin").write_bytes(pathlib.Path(build()).read_bytes()[:60])
        self.assertEqual(g.verdict(str(d / "trunc.bin"), out=out), "INCONCLUSIVE")
        self.assertIn("no gate file", out.getvalue())
        self.assertIn("gate file has 0 bytes", out.getvalue())
        self.assertIn("truncated", out.getvalue())


class Windowed(unittest.TestCase):
    def v(self, path):
        out = io.StringIO()
        return g.verdict(path, out=out), out.getvalue()

    def test_windows_cover_every_store_site(self):
        # counter/flag words cb[12], cb[12]+55; slot words cb[6]+n; record vec4s cb[4]+9n.., n < cb[0]
        view = 1 << 30
        w_rec = host_windows(CB, True, view)
        w_any = host_windows(CB, False, view)
        inside = lambda ws, lo, hi: any(a <= lo and hi <= b for a, b in ws)
        for ws in (w_rec, w_any):
            self.assertTrue(inside(ws, 4 * CB[12], 4 * CB[12] + 4))
            self.assertTrue(inside(ws, 4 * (CB[12] + 55), 4 * (CB[12] + 56)))
            self.assertTrue(inside(ws, 4 * CB[6], 4 * (CB[6] + CB[0])))
        self.assertTrue(inside(w_rec, 16 * CB[4], 16 * (CB[4] + 9 * CB[0])))
        self.assertFalse(inside(w_any, 16 * CB[4] + 4 * 256, 16 * (CB[4] + 9 * CB[0])))
        # clipped to the view, merged, sorted, at most 3
        self.assertEqual(host_windows([4, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0], True, 100), [(0, 100)])
        self.assertEqual(host_windows(CB, True, 0), [])

    def test_windowed_verdicts(self):
        r, o = self.v(build(order_c=[5, 3, 1, 0, 2, 4], windowed=True))
        self.assertEqual(r, "PASS_SORTED", o)
        self.assertIn("windowed True", o)
        self.assertEqual(self.v(build(windowed=True))[0], "PASS_EXACT")
        off = 16 * (10 + 9 * 4) + 7
        self.assertEqual(self.v(build(order_c=[1, 0, 2, 3, 4, 5], tamper=(0, off), windowed=True))[0], "FAIL")
        self.assertEqual(self.v(build(tamper=(2, 4 * 85), windowed=True))[0], "FAIL")
        self.assertEqual(self.v(build(n=0, windowed=True))[0], "INCONCLUSIVE")

    def test_cpu_params_mismatch(self):
        bad = list(CB)
        bad[4] += 1
        r, o = self.v(build(windowed=True, cpu_cb=bad))
        self.assertEqual(r, "INCONCLUSIVE", o)




def build_overlap(c_word8_ulp=0, c_int_change=False, c_word8=None):
    """EXP3015 shape: cb[6] = cb[12] = 0, so the counter word (55) lies inside the slot range [0, cap) of the slots UAV
    too; 60 items appended after 3. Optionally C's record word 8 (a float) is off by some ULP, or an integer word
    differs."""
    cb = [64, 0, 0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0]
    rng = random.Random(7)
    rec = bytearray(16 * (10 + 9 * 64)); slots = bytearray(4 * 64); ctr = bytearray(4 * 64)
    struct.pack_into("<I", ctr, 4 * 55, 3)
    A = [bytes(rec), bytes(slots), bytes(ctr)]
    items = []
    for i in range(60):
        w = [rng.randrange(1 << 32) for _ in range(36)]
        w[0] = 5000 + i
        w[8] = struct.unpack("<I", struct.pack("<f", 4751.0 + i))[0]
        items.append((rng.randrange(8) * 256, w))

    def run(order, ulp=0, intchg=False, w8=None):
        r, s, c = bytearray(A[0]), bytearray(A[1]), bytearray(A[2])
        for k, i in enumerate(order):
            idx = 3 + k
            slot, w = items[i]
            w = list(w)
            w[8] += ulp
            if w8 is not None and k == 0:
                w[8] = w8(w[8])
            if intchg and k == 0:
                w[3] ^= 1
            struct.pack_into("<I", s, 4 * idx, slot)
            struct.pack_into("<36I", r, 16 * (10 + 9 * idx), *w)
        struct.pack_into("<I", c, 4 * 55, 3 + len(order))
        return [bytes(r), bytes(s), bytes(c)]
    B = run(list(range(60)))
    C = run(list(reversed(range(60))), c_word8_ulp, c_int_change, c_word8)
    regions = [(3, 1, [struct.pack("<13I", *cb)], 0)]
    for s, slot in ((0, 1), (1, 3), (2, 4)):
        for lo, hi in host_windows(cb, slot == 1, len(A[s])):
            regions.append((0, slot, [A[s][lo:hi], B[s][lo:hi], C[s][lo:hi]], lo))
    regions.append((1, 1, [struct.pack("<13I", *cb) + bytes(64)], 0))
    blob = struct.pack("<4I", 0x4734384B, 2, len(regions), 0x97efffb3)
    for kind, slot, sets, base in regions:
        blob += struct.pack("<4I", kind, slot, len(sets), len(sets[0])) + struct.pack("<Q", base) + b"".join(sets)
    d = pathlib.Path(tempfile.mkdtemp())
    (d / "k48gate.bin").write_bytes(blob)
    return str(d / "k48gate.bin")


def f2u(x):
    return struct.unpack("<I", struct.pack("<f", x))[0]


def u2f(u):
    return struct.unpack("<f", struct.pack("<I", u))[0]


EXP3015_FILE = ROOT.parents[1] / ".local/experiments/EXP3015-k48/evidence/gate/k48gate.bin"


class Exp3015(unittest.TestCase):
    """EXP3015 (K48W): the counter word also sat in the slots UAV's captured range (cb[6] = cb[12] = 0) -> 'counter UAV
    not found: [3, 4]'. The counter is the UAV whose changes stay on the counter / flag words. Architect ruling
    2026-11-27 (registered before the K48W2 repeat): PASS_FLOAT = same items, slots and integer words; float words same
    sign and class and within relative 1e-4. EXP3015 itself stays INCONCLUSIVE as run and FAIL under the strict rule."""
    def v(self, path):
        out = io.StringIO()
        return g.verdict(path, out=out), out.getvalue()

    def test_counter_found_when_it_overlaps_the_slot_range(self):
        r, o = self.v(build_overlap())
        self.assertIn("K48_GATE_COUNTER candidates [3, 4] -> counter/flag-only [4]", o)
        self.assertEqual(r, "PASS_SORTED", o)
        self.assertIn("K48_GATE_FLOAT_DIST items 60 no float word differs", o)

    def test_float_rounding_is_pass_float(self):
        r, o = self.v(build_overlap(c_word8_ulp=3))
        self.assertEqual(r, "PASS_FLOAT", o)
        self.assertIn("w8 60/60 (100.0%) ulp p50 3 p99 3 max 3", o)

    def test_integer_difference_fails(self):
        r, o = self.v(build_overlap(c_word8_ulp=3, c_int_change=True))
        self.assertEqual(r, "FAIL", o)
        self.assertIn("slot or integer word differs", o)

    def test_just_outside_relative_bound_fails(self):
        r, o = self.v(build_overlap(c_word8=lambda u: f2u(u2f(u) * (1 + 1.2e-4))))
        self.assertEqual(r, "FAIL", o)
        self.assertIn("w8 rel>0.0001 x1", o)

    def test_just_inside_relative_bound_passes(self):
        r, o = self.v(build_overlap(c_word8=lambda u: f2u(u2f(u) * (1 + 0.8e-4))))
        self.assertEqual(r, "PASS_FLOAT", o)

    def test_nan_class_fails(self):
        r, o = self.v(build_overlap(c_word8=lambda u: 0x7fc00000))
        self.assertEqual(r, "FAIL", o)
        self.assertIn("w8 class num/nan x1", o)

    def test_zero_vs_nonzero_and_sign_fail(self):
        r, o = self.v(build_overlap(c_word8=lambda u: 0))
        self.assertEqual(r, "FAIL", o)
        self.assertIn("w8 class num/zero x1", o)
        r, o = self.v(build_overlap(c_word8=lambda u: u ^ 0x80000000))
        self.assertEqual(r, "FAIL", o)
        self.assertIn("w8 sign x1", o)

    @unittest.skipUnless(EXP3015_FILE.exists(), "EXP3015 gate file not in this checkout (.local)")
    def test_exp3015_file_strict_fail_then_pass_float(self):
        """RED/GREEN on the real file: the strict tool (c2b6c86c7) says FAIL, this one PASS_FLOAT."""
        old = subprocess.run(["git", "-C", str(ROOT), "show", "c2b6c86c7:tools/agx_k48_gate.py"], capture_output=True)
        if old.returncode:
            self.skipTest("c2b6c86c7 not in this checkout")
        d = pathlib.Path(tempfile.mkdtemp())
        (d / "old_gate.py").write_bytes(old.stdout)
        strict = subprocess.run([sys.executable, str(d / "old_gate.py"), str(EXP3015_FILE)], capture_output=True, text=True)
        self.assertIn("K48_GATE_VERDICT FAIL", strict.stdout)
        r, o = self.v(str(EXP3015_FILE))
        self.assertEqual(r, "PASS_FLOAT", o)
        self.assertIn("w8 24939/50266", o)


class Mt0K48(unittest.TestCase):
    """MT0-k48: counters at cb[12] + 16 / + 17 of the counter UAV (inside the captured window [cb12, cb12 + 56)),
    index computed from u30 = cb[12] in the blob, so any cb12 works; the same masking, readout and refusal rules as the
    traversal gate (agx_k48_gate.instrument)."""

    def path(self, trips=500, entries=64, b_word=None, c_extra=None, windowed=True):
        p = build(windowed=windowed)
        tag, regions = g.load(p)
        blob = bytearray(pathlib.Path(p).read_bytes())
        # locate the counter UAV region (slot 4) windows in the file and patch C (and B) words in place
        o = 16
        for r in range(len(regions)):
            kind, slot, sets, size = struct.unpack_from("<4I", blob, o)
            o += 16
            base = 0
            if windowed:
                base = struct.unpack_from("<Q", blob, o)[0]
                o += 8
            if kind == 0 and slot == 4:
                for w, n, k in ((CB[12] + 16, trips, 2), (CB[12] + 17, entries, 2)) + ((b_word, 1, 1),) * bool(b_word) \
                        + ((c_extra, 9, 2),) * bool(c_extra):
                    if n is None or not (base <= 4 * w < base + size):
                        continue
                    at = o + k * size + 4 * w - base
                    a0 = struct.unpack_from("<I", blob, o + 4 * w - base)[0]
                    struct.pack_into("<I", blob, at, (a0 + n) & 0xFFFFFFFF)
            o += sets * size
        pathlib.Path(p).write_bytes(bytes(blob))
        return p

    def v(self, p, **k):
        out = io.StringIO()
        return g.verdict(p, out=out, **k), out.getvalue()

    def test_counts_and_masking(self):
        v, out = self.v(self.path(), instrument_words={"trips": 16, "entries": 17})
        self.assertTrue(v.startswith("PASS"), out)
        self.assertIn("K48_GATE_INSTRUMENT trips 500 (word 46) entries 64 (word 47)", out)
        self.assertIn("mean_trips_per_lane 7.8125", out)
        self.assertEqual(self.v(self.path())[0], "FAIL")    # undeclared: the counter words differ

    def test_other_word_fails_and_ours_touching_is_wrong(self):
        self.assertEqual(self.v(self.path(c_extra=CB[12] + 18), instrument_words={"trips": 16, "entries": 17})[0], "FAIL")
        self.assertEqual(self.v(self.path(b_word=CB[12] + 16), instrument_words={"trips": 16, "entries": 17})[0],
                         "INSTRUMENT_WRONG")

    def test_wrap_guard(self):
        self.assertEqual(self.v(self.path(trips=1 << 31), instrument_words={"trips": 16, "entries": 17})[0], "INVALID")
        self.assertEqual(self.v(self.path(trips=10, entries=64), instrument_words={"trips": 16, "entries": 17})[0],
                         "INVALID")

    def test_free_word_proof(self):
        v, out = self.v(self.path(trips=None, entries=None), free=[16, 17])
        self.assertIn("K48_GATE_FREE_WORDS PASS", out)
        self.assertEqual(self.v(self.path(trips=2, entries=None), free=[16, 17])[0], "FAIL")


if __name__ == "__main__":
    unittest.main()
