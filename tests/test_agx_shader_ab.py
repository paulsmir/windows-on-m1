"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
In-run comparison of shader variants (agx_win32_shader_ab.h, tools/agx_ab_read.py, tools/agx_ab_blob.py):
- an order that favours a variant: over one period every variant must run equally often, follow every other variant equally
  often, and a linear drift must cancel inside each 2n-frame block; the reader's copy of the order must be the driver's;
- a list that is half accepted (a missing index, an odd count, a repeated kernel, a long path) must switch nothing on;
- a version 2 file whose ranges leave the code, or whose push layout differs from the driver's compile, must be refused:
  the constants would be loaded into other registers than the code reads;
- a reader that gives a dispatch another frame's job at the edges of a trace, accepts frames that ran another variant than
  registered, keeps blocks with missing frames, or passes a run whose A copy differs from A;
- one refused variant must not cost the kernel its other variants, must never be gated (it is our own code: a false PASS), and
  must have no result of its own; a file whose loaded uniform ranges differ from the driver's must be refused;
- the gate pass must write one file per variant and never reuse buffers of a gate that is still in flight;
- all of it stays inside the diagnostic define.
"""
import io
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))
import agx_ab_blob as blob  # noqa: E402
import agx_ab_read as ab  # noqa: E402
import agx_etw_schema as schema  # noqa: E402
from test_agx_shader_replace import Wiring, inside  # noqa: E402
from test_etw_submit_join import CTX, HZ, KMD, PID, UMD, US, jobdone  # noqa: E402

CC, CXX = shutil.which("clang") or shutil.which("cc"), shutil.which("c++") or shutil.which("clang++")

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "agx_win32_shader_ab.h"
#include "agx_win32_shader_replace.h"
static size_t slurp(const char *path, char *b, size_t n) {
  FILE *f = fopen(path, "rb"); size_t got = f ? fread(b, 1, n, f) : 0; if (f) fclose(f); return got;
}
int main(int argc, char **argv) {
  static char data[1 << 16];
  if (argc > 2 && !strcmp(argv[1], "list")) {
    static struct agx_ab_list l;
    const int ok = agx_ab_parse(data, slurp(argv[2], data, sizeof(data)), &l);
    printf("%d %u", ok, l.kernels);
    for (unsigned k = 0; k < l.kernels; ++k) printf(" %016llx/%u/%s", l.k[k].hash, l.k[k].count, l.k[k].path[l.k[k].count - 1]);
    return 0;
  }
  if (argc > 5 && !strcmp(argv[1], "range")) {
    uint32_t h = 2166136261u;
    for (int i = 2; i + 3 < argc; i += 4)
      h = agx_win32_replace_range(h, atoi(argv[i]), atoi(argv[i + 1]), atoi(argv[i + 2]), atoi(argv[i + 3]));
    printf("%u", h);
    return 0;
  }
  if (argc > 5 && !strcmp(argv[1], "blob")) { /* file, our push count, our constant base, our ranges */
    struct agx_win32_replace_blob b;
    const size_t n = slurp(argv[2], data, sizeof(data));
    const int r = agx_win32_replace_parse((const uint8_t *)data, n, &b);
    struct agx_win32_replace_info w = {.push_count = (uint16_t)atoi(argv[3]), .rodata_base = (uint16_t)atoi(argv[4]),
      .rodata_size_16 = 8, .nr_gprs = 9, .texture_state_count = 3,
      .ranges = (uint32_t)strtoul(argv[5], NULL, 10)};
    printf("%d", r);
    if (r != AGX_WIN32_REPLACE_OK) return 0;
    printf(" %d", agx_win32_replace_compatible(&b, &w));
    agx_win32_replace_apply(&b, &w);
    printf(" %u %u %u %u %u %u %u %u %u %u %u %u %u %02x", w.binary_size, w.preamble_offset, w.main_offset, w.main_size,
           w.nr_gprs, w.nr_preamble_gprs, w.push_count, w.scratch_size, w.preamble_scratch_size, w.rodata_base, w.rodata_offset,
           w.rodata_size_16, (unsigned)w.texture_state_count << 8 | w.sampler_state_count, b.code[0]);
    return 0;
  }
  for (unsigned n = 0; n < 10; ++n) for (unsigned long f = 0; f < 200; ++f) printf("%u ", agx_ab_variant(n, f));
  printf("\n%08x\n", agx_ab_word(1u, 3u, 0x12345ul));
  for (unsigned s = 0; s < 30; ++s) printf("%u ", agx_ab_gate_variant(s, 3u, 5u, 4u));
  return 0;
}
'''


@unittest.skipUnless(CC, "no host C compiler")
class Header(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.d = pathlib.Path(cls.tmp.name)
        (cls.d / "h.c").write_text(HARNESS)
        subprocess.run([CC, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(WINSYS), str(cls.d / "h.c"), "-o",
                        str(cls.d / "h")], check=True)
        cls.lines = cls.run_h().split("\n")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    @classmethod
    def run_h(cls, *args):
        return subprocess.run([str(cls.d / "h")] + [str(a) for a in args], check=True, capture_output=True, text=True).stdout

    def test_order_is_balanced_and_the_reader_has_the_same(self):
        flat = list(map(int, self.lines[0].split()))
        for n in range(10):
            got = flat[200 * n:200 * n + 200]
            if n < 2 or n > 8 or n % 2:
                self.assertEqual(set(got), {0}, n)
                continue
            self.assertEqual(got, [ab.order(n, f) for f in range(200)])
            period = [ab.order(n, f) for f in range(n * n)]
            self.assertEqual([period.count(v) for v in range(n)], [n] * n)
            within = [(period[i], period[i + 1]) for i in range(n * n - 1) if i % n != n - 1]
            self.assertEqual(sorted(within), sorted((a, b) for a in range(n) for b in range(n) if a != b))
            for b in range(0, n * n, 2 * n):    # a palindrome: every variant's mean position is the block's centre
                self.assertEqual(period[b:b + 2 * n], period[b:b + 2 * n][::-1])

    def test_event_word_and_gate_launches(self):
        self.assertEqual(self.lines[1], "23450301")
        self.assertEqual({i: int(v) for i, v in enumerate(self.lines[2].split()) if v != "0"}, {3: 1, 8: 2, 13: 3})

    def list(self, text):
        p = self.d / "list.txt"
        p.write_bytes(text.encode())
        return self.run_h("list", p)

    def test_list(self):
        a, b = "97ae4b027aa43c6c", "0123456789abcdef"
        good = f"# note\r\n{a} 0 -\r\n{a} 1 C:\\ab dir\\x.agxr\r\n\n{b} 0 -\n{b} 1 y"
        self.assertEqual(self.list(good), f"1 2 {a}/2/C:\\ab dir\\x.agxr {b}/2/y")
        for bad in ("", "# only a note\n", f"{a} 0 -\n", f"{a} 1 x\n", f"{a} 0 x\n", f"{a} 0 -\n{a} 1 -\n",
                    f"{a} 0 -\n{a} 2 x\n", f"{a} 0 -\n{a} 1 x\n{a} 2 y\n", f"{a} 0 -\n{b} 1 x\n",
                    f"{a} 0 -\n{a} 1 x\n{a} 0 -\n{a} 1 x\n", f"{a} 0 -\n{a} 1 " + "p" * 260 + "\n",
                    f"{a[:-1]} 0 -\n{a[:-1]} 1 x\n", f"{a} 0 -\n{a} 1 x\n{b} 0 -\n",
                    f"{a} 0 -\n" + "".join(f"{a} {i} x\n" for i in range(1, 10))):
            self.assertEqual(self.list(bad), "0 0", bad[:80])

    PART = dict(binary=1024, preamble_offset=512, main_offset=128, main_size=300, has_preamble=1, nr_gprs=113,
                nr_preamble_gprs=20, push_count=66, rodata_offset=960, rodata_base=70, rodata_size_16=32, scratch=64,
                preamble_scratch=16, texture_states=2, sampler_states=1)

    def blob(self, push=66, base=70, cut=0, ours=0, **change):
        p = self.d / "b.agxr"
        data = blob.pack({**self.PART, **change}, bytes(i & 255 for i in range(7, 1031)))
        p.write_bytes(data[:len(data) - cut])
        return self.run_h("blob", p, push, base, ours)

    def test_version_2_carries_the_whole_compile(self):
        self.assertEqual(self.blob(), "1 1 1024 512 128 300 113 20 66 64 16 70 960 32 513 07")

    def test_version_2_refuses_other_push_layouts(self):
        self.assertEqual(self.blob(push=64).split()[:2], ["1", "0"])
        self.assertEqual(self.blob(base=72).split()[:2], ["1", "0"])
        self.assertEqual(self.blob(base=72, rodata_size_16=0).split()[:2], ["1", "1"])   # no constants: nothing to place

    def test_version_2_refuses_other_uniform_ranges(self):
        line = "PUSH reserved 40 ranges 0:8:8:8 8:8:392:28 36:8:668:4"
        same = blob.ranges_hash(line)
        self.assertEqual(self.run_h("range", *re.findall(r"\d+", line.split("ranges")[1])), str(same))
        self.assertEqual(self.blob(ranges=same, ours=same).split()[:2], ["1", "1"])
        for other in ("0:8:8:8 8:8:392:28 36:8:672:4", "0:8:8:8 8:8:392:28", "0:8:8:8 8:9:392:28 36:8:668:4"):
            self.assertEqual(self.blob(ranges=blob.ranges_hash(other), ours=same).split()[:2], ["1", "0"], other)
        self.assertEqual(self.blob(ranges=0, ours=same).split()[:2], ["1", "1"])     # an older file states nothing

    def test_version_2_refuses_ranges_outside_the_code(self):
        for change in (dict(main_size=0), dict(main_size=1000), dict(main_offset=64), dict(main_offset=1024),
                       dict(preamble_offset=1024), dict(rodata_offset=1000), dict(rodata_offset=0xfffffff0), dict(nr_gprs=0),
                       dict(nr_gprs=257), dict(nr_preamble_gprs=0), dict(push_count=0), dict(push_count=513),
                       dict(texture_states=256), dict(scratch=1 << 20)):
            self.assertEqual(self.blob(**change), "3", change)
        self.assertEqual(self.blob(cut=4), "2")

    def test_pack_refuses_an_incomplete_part(self):
        with self.assertRaises(ValueError):
            blob.pack({k: v for k, v in self.PART.items() if k != "rodata_base"}, bytes(1024))
        with self.assertRaises(ValueError):
            blob.pack(self.PART, bytes(1000))


TAG = 0x7aa43c6c
NAMES = ["A", "Acopy", "X", "Y"]


def trace(frames=2000, cost=(0.0, 0.0, -0.10, 0.20), lose=(), wrong=(), head=3, start=65000, seed=5):
    """One compute job C0 (5 launches of the tested kernel) and one render job per frame, a drifting base time, KMD jobs of
    <head> frames before the UMD session. The frame number crosses 16 bits."""
    rng = random.Random(seed)
    t, seq, dseq, fence, umd, kmd = 10 * HZ, 0, 0, 100, [], []

    def job(kind, ms, seen=True):
        nonlocal t, seq, fence
        fence += 1
        if seen:
            seq += 1
            umd.append((UMD, schema.SUBMIT_EVENT, PID, dict(Sequence=seq, Context=CTX, Kind=kind, Status=0, CommandBytes=72,
                                                            PrivateBytes=24, Recorded=dseq, Qpc=t)))
        kmd.append(jobdone(fence, kind == schema.SUBMIT_KIND_COMPUTE, t + 100 * US, round(ms * HZ / 1000)))
        t += 200 * US

    for f in range(start - head, start + frames):
        seen = f >= start
        v = ab.order(4, f)
        if f in wrong:
            v = (v + 1) % 4
        if seen:
            for k in range(5):
                dseq += 1
                if (f, k) not in lose:
                    umd.append((UMD, schema.DISPATCH_EVENT, PID, dict(
                        Sequence=dseq, ShaderHash=TAG, GroupsX=0, GroupsY=0, GroupsZ=0, ThreadsX=64, ThreadsY=1, ThreadsZ=1,
                        Indirect=1, IndirectOffset=0, Split=(v + 1) << 8 | (f & 0xffff) << 16, Qpc=t)))
                t += 5 * US
        job(schema.SUBMIT_KIND_COMPUTE, 5.0 + 0.001 * (f - start) + cost[v] + rng.gauss(0, 0.02), seen)
        # an irregular second render keeps the kind pattern unique, as real frames do
        job(schema.SUBMIT_KIND_RENDER, 1.0, seen)
        if rng.random() < 0.2:
            job(schema.SUBMIT_KIND_RENDER, 0.1, seen)
        t += 10000 * US
    return kmd + umd


class Reader(unittest.TestCase):
    def read(self, events, window=(0, 1000), known=()):
        frames, dropped, hz, pid = ab.collect(events, {TAG})
        self.assertEqual(pid, PID)
        out = io.StringIO()
        ok = ab.report("7aa43c6c", NAMES, frames[TAG], hz, window, known, out)
        return ok, out.getvalue(), frames[TAG], dropped[TAG]

    def test_differences_come_back_despite_the_drift(self):
        ok, text, frames, dropped = self.read(trace(), known=[("X", -0.10, 0.005)])
        self.assertTrue(ok, text)
        got = {m[0]: float(m[1]) for m in re.findall(r"^  (\w+) +([+-][\d.]+) \+-", text, re.M)}
        self.assertAlmostEqual(got["X"], -0.10, delta=0.005)
        self.assertAlmostEqual(got["Y"], 0.20, delta=0.005)
        self.assertAlmostEqual(got["Acopy"], 0.0, delta=0.005)
        self.assertGreater(len(frames), 1990)
        self.assertGreater(max(frames), 0xffff)     # the 16-bit frame number was continued, not wrapped
        self.assertIn("AB_KNOWN 7aa43c6c X", text)

    def test_edge_dispatches_are_dropped_not_moved(self):
        events = trace(frames=400)
        umd = [e for e in events if e[0] == UMD]
        kmd = [e for e in events if e[0] == KMD]
        _, _, frames, dropped = self.read(umd + kmd[:-40])      # the KMD session stopped first
        want = {f: ab.order(4, f) for f in frames}
        self.assertEqual({f: r[0] for f, r in frames.items()}, want)
        self.assertGreater(sum(dropped.values()), 5)
        for f, (v, ms, *_) in frames.items():
            self.assertAlmostEqual(ms, 5.0 + 0.001 * (f - 65000) + (0.0, 0.0, -0.10, 0.20)[v], delta=0.12)

    def test_an_a_copy_that_differs_fails(self):
        ok, text, _, _ = self.read(trace(cost=(0.0, 0.05, -0.10, 0.20)))
        self.assertFalse(ok)
        self.assertRegex(text, r"AB_NOISE 7aa43c6c .* FAIL")

    def test_a_missed_known_answer_fails(self):
        ok, text, _, _ = self.read(trace(), known=[("X", -0.39, 0.02)])
        self.assertFalse(ok)
        self.assertRegex(text, r"AB_KNOWN 7aa43c6c X .* FAIL")

    def test_another_variant_than_registered_fails(self):
        ok, text, _, _ = self.read(trace(wrong={65500}))
        self.assertFalse(ok)
        self.assertIn("AB_FAIL order", text)

    def test_an_incomplete_block_is_dropped_whole(self):
        frames = {f: (ab.order(4, f), 1.0) for f in range(64)}
        self.assertEqual(len(ab.blocks(frames, 4)), 8)
        del frames[13]
        self.assertEqual([b for b, _ in ab.blocks(frames, 4)], [0, 16, 24, 32, 40, 48, 56])

    def test_render_jobs_by_statistics_order(self):
        # a frame = C0 R1 C2 R3 C4 R5 C6 R7; the pixel statistic costs R5 0.2 ms; one frame has a foreign fifth render
        jobs, events, fence = {}, [], 100
        for f in range(400):
            for k in range(8 if f != 77 else 9):
                fence += 1
                compute = k % 2 == 0 and k < 8
                e = jobdone(fence, compute, fence * 1000 * US, 24000)
                ms = {1: 0.8, 3: 0.9, 5: 2.0 + 0.001 * f + (0.2 if ab.order(4, f) < 2 else 0.0)}.get(k, 0.3)
                if not compute:
                    e[3].update(FwTaEnd=1000, FwStamp3dEnd=1000 + round(ms * HZ / 1000))
                events.append(e)
                if k == 0:
                    jobs[f] = (fence, fence * 1000 * US)
        r = ab.renders(events, TAG, jobs)
        self.assertNotIn(77, r["R5"])
        self.assertNotIn(399, r["R5"])      # its end is unknown
        out = io.StringIO()
        self.assertTrue(ab.report("R5-3D", ["A", "Acopy", "off", "offcopy"], r["R5"], HZ, (0, 1e9), (), out), out.getvalue())
        self.assertRegex(out.getvalue(), r"off +-0\.200")
        self.assertRegex(out.getvalue(), r"offcopy +-0\.200")

    def kit(self, gates="PASS_EXACT PASS_FLOAT_OPSCALE PASS_SORTED", refused=0, change=None, setup=1,
            cost=(0.0, 0.0, -0.10, 0.20), need=None, known=True, own=0):
        """The kit form on real files: index 1 ours (version 2), 2 Apple's (version 1), 3 the control."""
        with tempfile.TemporaryDirectory() as tmp:
            d = pathlib.Path(tmp)
            rows, umd = ["97ae4b027aa43c6c 0 -", "#name 7aa43c6c 0 A"], ["measure-d3d12-ab-setup hr=0x0 pid=%d tid=1 session=1 qpc=5 "
                                                                       "%08x 1 981fb673 0 0 0" % (PID, setup)]
            for i, name, version in ((1, "Acopy", 2), (2, "X", 1), (3, "Y", 2)):
                code = bytes([i]) * 256
                (d / (name + ".agxr")).write_bytes(b"AGXR" + struct.pack("<I", version) + bytes(56 if version == 2 else 24) + code)
                rows += [r"97ae4b027aa43c6c %d C:\k48\ab\%s.agxr" % (i, name), "#name 7aa43c6c %d %s" % (i, name),
                         "# gate 7aa43c6c %d %s" % (i, need or ("exact" if version == 2 else "float"))]
                umd.append("measure-d3d12-ab-variant hr=0x0 pid=%d tid=1 session=1 qpc=6 7aa43c6c %08x %08x 00000068 %08x %08x" % (
                    PID, i, 2 if i == refused else 1, len(code), blob.fnv(code if i != change else b"other")))
            rows += ["#control 7aa43c6c Y 0.05", "#window 0 1000"] + ["#known 7aa43c6c:X:-0.10:0.01"] * known
            if own:
                umd.append("measure-d3d12-ab-own hr=0x0 pid=%d tid=1 session=1 qpc=6 7aa43c6c 00000100 %08x 28 1 1" % (
                    PID, blob.fnv(bytes([own]) * 256)))
            (d / "list.txt").write_text("\n".join(rows) + "\n")
            (d / "umd.log").write_text("\n".join(umd) + "\n")
            (d / "gates.txt").write_text("".join("7aa43c6c %d %s\n" % (i + 1, v) for i, v in enumerate(gates.split())))
            (d / "dump").write_text("")
            out = io.StringIO()
            with mock.patch.object(ab.etw, "read_dump", lambda f: trace(cost=cost)):
                rc = ab.main([str(d / "dump"), "--list", str(d / "list.txt"), "--umd", str(d / "umd.log"),
                              "--gates", str(d / "gates.txt")], out)
        lines = out.getvalue().splitlines()
        self.assertTrue(all(line.startswith("AB_") for line in lines), lines)
        self.assertEqual(rc == 0, lines[-1] == "AB_RESULT VALID 7aa43c6c", lines[-1])
        return lines[-1], lines

    def test_kit_form(self):
        self.assertEqual(self.kit()[0], "AB_RESULT VALID 7aa43c6c")
        # a refused variant (index 2) loses only its own result, and needs no gate
        last, lines = self.kit(refused=2, gates="PASS_EXACT MISSING PASS_EXACT", known=False)
        self.assertEqual(last, "AB_RESULT VALID 7aa43c6c")
        self.assertIn("AB_REFUSED 7aa43c6c X: state 2", lines)
        self.assertEqual(sum(line.startswith("AB_NOT_MEASURED 7aa43c6c X") for line in lines), 1)
        self.assertFalse(any(re.match(r"AB_ X\b", line) for line in lines), lines)
        self.assertTrue(any(re.match(r"AB_ Y\b", line) for line in lines), lines)
        self.assertEqual(self.kit(refused=1, known=False)[0], "AB_RESULT VOID refused_7aa43c6c_Acopy")     # no noise without the A copy
        self.assertEqual(self.kit(refused=3, known=False)[0], "AB_RESULT VOID control_7aa43c6c")
        self.assertIn("AB_OWN 7aa43c6c SAME", self.kit(own=1)[1])
        self.assertIn("AB_OWN 7aa43c6c OTHER", self.kit(own=2)[1])
        self.assertEqual(self.kit(change=3)[0], "AB_RESULT VOID binary_7aa43c6c_Y")
        self.assertEqual(self.kit(setup=4)[0], "AB_RESULT VOID setup_state_4")
        self.assertEqual(self.kit(gates="PASS_FLOAT_OPSCALE PASS_EXACT PASS_EXACT")[0], "AB_RESULT VOID gate_7aa43c6c_Acopy")
        self.assertEqual(self.kit(gates="PASS_EXACT")[0], "AB_RESULT VOID gate_7aa43c6c_X,gate_7aa43c6c_Y")
        # an image is compared word for word: only PASS_EXACT counts
        self.assertEqual(self.kit(gates="PASS_EXACT PASS_EXACT PASS_EXACT", need="image")[0], "AB_RESULT VALID 7aa43c6c")
        self.assertEqual(self.kit(gates="PASS_EXACT PASS_SORTED INCONCLUSIVE", need="image")[0],
                         "AB_RESULT VOID gate_7aa43c6c_X,gate_7aa43c6c_Y")
        self.assertEqual(self.kit(cost=(0.0, 0.0, -0.10, 0.0))[0], "AB_RESULT VOID control_7aa43c6c")
        self.assertEqual(self.kit(cost=(0.0, 0.05, -0.10, 0.20))[0], "AB_RESULT VOID reader")

    def test_the_every_dispatch_arm_still_joins_with_the_variant_in_the_word(self):
        import agx_etw_frame_budget as etw
        from test_etw_submit_join import model
        umd, kmd, _ = model(frames=20, head=5, tail=5)
        plain, _, _ = etw.submit_join(kmd + umd, PID)
        for e in umd:
            if e[1] == schema.DISPATCH_EVENT:
                e[3]["Split"] |= 0x12340200
        marked, _, _ = etw.submit_join(kmd + umd, PID)
        self.assertEqual({d: j["Fence"] for d, j in plain.items()}, {d: j["Fence"] for d, j in marked.items()})
        self.assertGreater(len(marked), 100)


@unittest.skipUnless(CXX, "no host C++ compiler")
class GatePass(unittest.TestCase):
    def test_one_file_per_variant_and_no_reuse_in_flight(self):
        """tests/host/k48_gate_host.cpp trabnext: gates two variants through the real header; a gate whose buffers are
        still held must make the next one refuse."""
        import agx_trav_gate
        with tempfile.TemporaryDirectory() as tmp:
            d = pathlib.Path(tmp)
            exe = d / "h"
            subprocess.run([CXX, "-std=c++17", "-Wall", "-Werror", "-Wno-unused-function", "-I", str(WINSYS), "-o", str(exe),
                            str(ROOT / "tests/host/k48_gate_host.cpp")], check=True, capture_output=True, text=True)
            out = subprocess.run([str(exe), str(d), "travnext"], check=True, capture_output=True, text=True).stdout
            self.assertIn("NEXT 1 1 held 0 after 1", out)
            for v in (1, 2):
                self.assertTrue((d / f"abgate-7aa43c6c-{v}.bin").stat().st_size > 1000)
            self.assertFalse((d / "k48gate.bin").exists())
            self.assertIn("LIVE 0", out)
            tag, _ = agx_trav_gate.g.load(str(d / "abgate-7aa43c6c-2.bin"))
            self.assertEqual((tag, agx_trav_gate.g.load.meta["nth"]), (TAG, 605))


class RefusedVariant(unittest.TestCase):
    def test_the_driver_keeps_the_others_and_never_gates_it(self):
        ddi = (ROOT / "drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp").read_text()
        body = ddi[ddi.index("static void AbCompile("):]
        body = body[:body.index("\n}")]
        self.assertRegex(body, r"if \(!taken\) pso->ab_refused \|= 1u << v;\s+if \(FAILED\(hr\)\) \{\s+AbDestroy\(owner, pso\);\s+return;")
        self.assertIn("!(gate_pso->ab_refused & (1u << ab_gate)) && AgxD3d12OwnerK48GateNext(", ddi)


class Define(unittest.TestCase):
    def test_only_in_diagnostic_builds(self):
        ddi = (ROOT / "drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp").read_text()
        for needle in ("AgxD3d12OwnerAb", "agx_ab_variant", "agx_win32_shader_ab.h", "g_ab_frame", "ab_count", "ab_refused", "AbCompile",
                       "AbDestroy", "etw_split |= ab_word"):
            self.assertTrue(inside(ddi, needle, Wiring.D), needle)
        for name, needles in (("agx_d3d12_windows.h", ("AgxD3d12OwnerAb", "AgxD3d12OwnerK48GateNext")),
                              ("agx_d3d12_windows.cpp", ("agx_win32_shader_ab.h", "g_ab_", "APPLE_AGX_D3D12_AB_", "ab_stats_off",
                                                         "measure-d3d12-ab-"))):
            src = (WINSYS / name).read_text()
            for needle in needles:
                self.assertTrue(inside(src, needle, Wiring.D), needle)


if __name__ == "__main__":
    unittest.main()
