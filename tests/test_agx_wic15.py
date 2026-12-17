"""GPU-line WIC decoder (tools/agx_wic15.py) on synthetic WIC1 captures shaped like macOS 15.7.8 (EXP2965 rings).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The macOS work-item capture is diffed against our own items by position (R5/R7) without trusting 15.x offsets. A wrong
ring role (the v15 message pipe-type field at +0x10), a wrong TA<->3D pairing, a frame-ordinal error or a microsequence
false positive would compare the wrong jobs or report noise as a firmware difference.
"""
import io
import json
import pathlib
import struct
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import agx_wic15 as w  # noqa: E402

REC = struct.Struct("<4sHHIQQI")
KV = 0xffffffa0_c0500000


def rec(kind, ring, item, t_us, va, data, flags=0):
    return REC.pack(kind.ljust(4).encode(), ring, flags, item, t_us, va, len(data)) + data


def msg(cq, pipe, queue, seq):
    return struct.pack("<QQII", 0, cq, pipe, (queue << 16) | seq)


def microseq(start, fin):
    return struct.pack("<8I", 0x101, start, 0, 0, fin, 0x40000018, 0, 0) + bytes(0x1e0)


def long_microseq(start, fin):
    """EXP2992 shape: a render microsequence whose Finalize lies past 0x200 (the KMD captures pointees up to 0x800)."""
    return struct.pack("<2I", 0x101, start) + bytes(0x3f8) + struct.pack("<2I", fin, 0x40000018) + bytes(0x3f8)


def ms_blob(mode, start, fin):
    if mode == "compute":   # EXP2987: the TA-ring barrier's compute sequence must not count as render
        return microseq(0x29, 0x2a)
    if mode == "long":
        return long_microseq(start, fin)
    return microseq(start, fin)


def work_item(shared, config, own):
    body = struct.pack("<4Q", *shared) + struct.pack("<Q", own) + struct.pack(f"<{len(config)}I", *config)
    return body + bytes(0x200 - len(body))


def capture(frames=3, r5_config=0xfe, with_ms=True, with_cl=False, ms_mode="sub"):
    """frames of 5 TA kicks (R1 R3 R5 R7 e17) with CL kicks between; TA ring 7, 3D ring 8, CL ring 9 (pipe types 0/1/2)."""
    out, kseq, item, t = [], [], 0, 1000
    for f in range(frames):
        for o in range(5):
            kseq.append((t, 0x0a))
            if with_cl:
                cw = work_item([KV + 0xc00000 + 0x40 * j for j in range(4)], [0x7700 + o], KV + 0xb00000 + item * 0x40)
                out.append(rec("MSG", 9, 10000 + item, t, KV, msg(KV + 0x66acc0, 2, 13, item)))
                out.append(rec("WI", 9, 10000 + item, t, KV + 0x400000 + item * 0x1000, cw))
            t += 100
            kseq.append((t, 0x08))
            shared = [KV + 0x10000 * (f * 5 + o) + 0x40 * j for j in range(4)]
            cfg = [0x1234, r5_config if o == 2 else 0xff, 0x8000 + o]
            ta = work_item(shared, cfg, KV + 0x900000 + item * 0x40)
            if with_ms and ms_mode == "wi":   # inside the work item only: not a pointee
                ta = ta[:0x100] + microseq(0x22, 0x23)[:0x100]
            out.append(rec("MSG", 7, item, t + 10, KV, msg(KV + 0x10000, 0, 14, item * 3)))
            out.append(rec("WI", 7, item, t + 10, KV + 0x200000 + item * 0x1000, ta))
            if with_ms and ms_mode != "wi":
                out.append(rec("SUB", 7, item, t + 10, KV + 0x300000 + item * 0x200, ms_blob(ms_mode, 0x22, 0x23)))
            item += 1
            d3 = work_item(shared, cfg + [0x4242], KV + 0xa00000 + item * 0x40)
            out.append(rec("MSG", 8, item, t + 40, KV, msg(KV + 0x12cc0, 1, 15, item * 3)))
            out.append(rec("WI", 8, item, t + 40, KV + 0x200000 + item * 0x1000, d3))
            if with_ms and ms_mode != "wi":
                out.append(rec("SUB", 8, item, t + 40, KV + 0x300000 + item * 0x200, ms_blob(ms_mode, 0x24, 0x25)))
            item += 1
            t += 300
        t += 10000   # frame gap > 4 ms
    ks = b"".join(struct.pack("<IB", a, b) for a, b in kseq)
    out.append(rec("KSEQ", 0, 0, t, 0, ks))
    hdr = json.dumps({"chan_layout": "v15", "msg_layout": "v15", "rings": [7, 8]}).encode()
    blob = b"WIC1" + struct.pack("<III", 1, len(hdr), 0) + hdr + b"".join(out)
    f = tempfile.NamedTemporaryFile(suffix=".wic", delete=False)
    f.write(blob); f.close()
    return f.name


class Decode(unittest.TestCase):
    def test_compute_positions(self):
        a = w.analyse(*w.read(capture(with_cl=True)))
        self.assertEqual(a["roles"][9]["role"], "CL")
        labels = [a["positions"][k] for k in sorted(a["positions"]) if k[0] == 9]
        self.assertEqual(labels[:5], ["C0", "C2", "C4", "C6", "C8"])
        self.assertIn(("C4", "CL"), a["stable"])
        self.assertIn(0x7702, a["stable"][("C4", "CL")])

    def test_check_predicates(self):
        # positive: 34 frames, every TA/3D item with a Start/Finalize microsequence, no low SUBs
        out = io.StringIO()
        self.assertTrue(w.check(w.analyse(*w.read(capture(frames=34))), out))
        self.assertIn("WIC_CHECK render_microseq R5 3D frames 34", out.getvalue())
        # negative: no microsequence (the EXP2987 shape), too few frames
        out = io.StringIO()
        self.assertFalse(w.check(w.analyse(*w.read(capture(frames=34, with_ms=False))), out))
        self.assertIn("WIC_CHECK render_microseq R7 TA frames 0 (need >= 32) FAIL", out.getvalue())
        self.assertFalse(w.check(w.analyse(*w.read(capture(frames=3))), io.StringIO()))

    def test_render_microseq_is_role_specific_and_full_length(self):
        # EXP2987/2992: a compute sequence in the TA/3D items, or one inside the work item's own bytes, is not render
        for mode in ("compute", "wi"):
            out = io.StringIO()
            self.assertFalse(w.check(w.analyse(*w.read(capture(frames=34, ms_mode=mode))), out), mode)
            self.assertIn("WIC_CHECK render_microseq R5 TA frames 0", out.getvalue(), mode)
        # a render sequence whose Finalize lies past 0x200 of a 0x800 pointee counts
        out = io.StringIO()
        self.assertTrue(w.check(w.analyse(*w.read(capture(frames=34, ms_mode="long"))), out), out.getvalue())
        self.assertIn("WIC_CHECK render_microseq R7 3D frames 34", out.getvalue())

    def test_v15_message_fields(self):
        m = w.decode_msg_v15(msg(0xffffffa0c0510000, 1, 15, 0x1234))
        self.assertEqual((m["cq"], m["pipe"], m["queue"], m["seq"]), (0xffffffa0c0510000, 1, 15, 0x1234))

    def test_roles_pairs_positions(self):
        a = w.analyse(*w.read(capture()))
        self.assertEqual(a["roles"][7]["role"], "TA")
        self.assertEqual(a["roles"][8]["role"], "3D")
        self.assertTrue(a["roles"][7]["index_agrees"] and a["roles"][8]["index_agrees"])
        self.assertEqual(a["roles"][7]["group"], 2)
        self.assertEqual(a["frames"], 3)
        self.assertEqual(a["complete_frames"], 3)
        self.assertEqual(sum(1 for _, b, _ in a["pairs"] if b is not None), 15)
        # every pair shares the 4 render pointers, never a neighbour's
        self.assertTrue(all(s == 4 for _, b, s in a["pairs"] if b is not None))
        labels = [a["positions"][k] for k in sorted(a["positions"]) if k[0] == 7]
        self.assertEqual(labels[:5], ["R1", "R3", "R5", "R7", "e17"])
        self.assertEqual(sorted(v for v in set(a["positions"].values()) if not v.startswith("C")), sorted(w.APPLE5))

    def test_low_addresses_never_pointers(self):
        # EXP2987: a header range starting at 0 must not turn small integers into pointers or SUBs into items
        w.set_ranges({"va_ranges": [["0x0", "0xffffffa0210479db"]]})
        self.assertFalse(w.kva(0x88))
        self.assertTrue(w.kva(0xffffffa000400000))
        w.set_ranges({})

    def test_header_va_ranges(self):
        w.set_ranges({"va_ranges": [["0x1500000000", "0x15ffffffff"]]})
        self.assertTrue(w.kva(0x1503800000) and not w.kva(KV))
        w.set_ranges({})
        self.assertTrue(w.kva(KV) and not w.kva(0x1503800000))

    def test_ours_period_frames_and_v13_message(self):
        # ours: back-to-back frames, the longest gap (C0) precedes R1; start mid-frame (first kick is R5)
        cyc = [7000, 3800, 3000, 2700]
        kk, t = [(0, 4)], 0
        for i in range(13):
            t += cyc[(i + 2) % 4]                      # gap before kick i+1
            kk.append((t, 4))
        fr = w.frames(kk, kick=4, period=4)
        labels = [w.label(o, s) for _, o, s, _ in fr]
        self.assertEqual(labels[:4], ["R1", "R3", "R5", "R7"])
        self.assertEqual(len({f for *_, f in fr}), len(fr) // 4 + (1 if len(fr) % 4 else 0))
        m = w.decode_msg({"msg_layout": "v13"}, struct.pack("<IQIIIQ", 1, 0x1503850000, 7, 3, 0, 0).ljust(0x30, b"\0"))
        self.assertEqual((m["pipe"], m["cq"], m["seq"]), (1, 0x1503850000, 7))

    def test_labels_apple_and_ours(self):
        self.assertEqual([w.label(i, 5) for i in range(5)], list(w.APPLE5))
        self.assertEqual([w.label(i, 4) for i in range(4)], ["R1", "R3", "R5", "R7"])
        self.assertEqual(w.label(2, 7), "pos2")

    def test_microseq_ops_and_noise(self):
        ops = w.microseq_ops(microseq(0x24, 0x25))
        self.assertEqual([n for _, n in ops], ["WaitForIdle", "StartFragment", "FinalizeFragment", "RetireStamp"])
        # counts and small integers are not a microsequence (no Start/Finalize pair)
        self.assertIsNone(w.microseq_ops(struct.pack("<8I", 1, 2, 3, 0x10, 0x18, 0x19, 2, 1) + bytes(0x1e0)))
        self.assertIsNone(w.microseq_ops(struct.pack("<4I", 0x22, 1, 2, 3) + bytes(0x1f0)))   # Start without Finalize

    def test_stable_value_diff_by_position(self):
        mac = w.analyse(*w.read(capture(r5_config=0xfe)))
        ours = w.analyse(*w.read(capture(r5_config=0xffffffff)))
        out = io.StringIO()
        w.report(mac, ours, out)
        text = out.getvalue()
        r5 = [l for l in text.splitlines() if l.startswith("WIC_DIFF R5 TA")][0]
        self.assertIn("macos_only=['0xfe']", r5)
        self.assertIn("ours_only=['0xffffffff']", r5)
        r7 = [l for l in text.splitlines() if l.startswith("WIC_DIFF R7 TA")][0]
        self.assertIn("macos_only=[] ours_only=[]", r7)
        self.assertIn("WIC_MICROSEQ R5 3D macos=4 ops ours=4 ops same=True", text)


if __name__ == "__main__":
    unittest.main()
