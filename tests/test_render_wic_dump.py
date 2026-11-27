"""WICDUMP core (render-admission/include/render_wic_dump.h) on the host, and its records through tools/agx_wic15.py.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The receipt-only work-item dump runs inside the KMD publish path. It must copy only firmware objects of the caller's
table (never dereference a pointer outside it), stay inside its slot bound, count drops instead of waiting, stop at
the per-pipe limit, take the right ring entries for a publish that added one or two work items, and write records the
WIC1 decoder reads (MSG/WI/SUB/MISS headers, payloads, item ids).
"""
import json
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
INC = ROOT / "drivers/apple-agx/render-admission/include"
sys.path.insert(0, str(ROOT / "tools"))
import agx_wic15 as w  # noqa: E402

C = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ADMISSION_WIC_INC(p) __atomic_add_fetch((p), 1u, __ATOMIC_SEQ_CST)
#define ADMISSION_WIC_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define ADMISSION_WIC_LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#include "render_wic_dump.h"
#define BASE 0x1503800000ULL
static unsigned char ta[1564], d3[2420], ms[4096], bm[188], outside[64];
static ADMISSION_WIC_OBJECT objs[4];
static unsigned long long rb[16];
static void put64(unsigned char *p, unsigned long long v) { memcpy(p, &v, 8); }
static void msg(unsigned char *m, unsigned long long cq, unsigned head) {
  memset(m, 0, 0x30); put64(m + 4, cq); memcpy(m + 12, &head, 4); }
int main(int argc, char **argv) {
  static ADMISSION_WIC_STATE s; static unsigned used[8]; static ADMISSION_WIC_KICK kicks[ADMISSION_WIC_KICK_CAPACITY];
  { /* EXP2987: an object at GpuVa 0 must never resolve a small integer */
    static unsigned char low[256]; unsigned off = 0;
    ADMISSION_WIC_OBJECT zero = {0ULL, low, sizeof(low), 0};
    printf("lowobj %d\n", AdmissionWicFind(&zero, 1, 0x88, &off) != 0);
  }
  unsigned char m[0x30]; unsigned i; FILE *f; (void)argc;
  unsigned char *buf = calloc(8, ADMISSION_WIC_SLOT_BYTES), *out = malloc(ADMISSION_WIC_SLOT_BYTES);
  for (i = 0; i < sizeof(ta); ++i) ta[i] = (unsigned char)i;
  for (i = 0; i < sizeof(d3); ++i) d3[i] = (unsigned char)(i * 3);
  memset(ms, 0, sizeof(ms)); memset(bm, 0x5a, sizeof(bm)); memset(outside, 0xee, sizeof(outside));
  objs[0] = (ADMISSION_WIC_OBJECT){BASE + 0x10000, ta, sizeof(ta), 0};
  objs[1] = (ADMISSION_WIC_OBJECT){BASE + 0x20000, d3, sizeof(d3), 0};
  objs[2] = (ADMISSION_WIC_OBJECT){BASE + 0x30000, ms, sizeof(ms), 0};
  objs[3] = (ADMISSION_WIC_OBJECT){BASE + 0x40000, bm, sizeof(bm), 0};
  /* TA item points at the microsequence (+0x40), at BM, twice at BM (dup), at itself, and outside the table */
  put64(ta + 0x10, BASE + 0x30040); put64(ta + 0x18, BASE + 0x40000); put64(ta + 0x20, BASE + 0x40000);
  put64(ta + 0x28, BASE + 0x10000); put64(ta + 0x30, (unsigned long long)(size_t)outside); put64(ta + 0x38, 0x9000000000ULL);
  /* 3D item: 30 distinct pointers into the microsequence -> SUB_MAX bound */
  for (i = 0; i < 30; ++i) put64(d3 + 0x100 + 8 * i, BASE + 0x30000 + 0x80 * i);
  s.Slots = 4; s.MaxTa = 2; s.Max3d = 1; s.Buffer = buf; s.SlotUsed = used; s.Kicks = kicks;
  /* publish 1: TA head 2 (first sighting -> one item rb[1]) */
  rb[0] = BASE + 0x40000; rb[1] = BASE + 0x10000;
  msg(m, BASE + 0x50000, 2); printf("cap1 %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 16, objs, 4, 100));
  /* publish 2: TA head 4 adds two entries: rb[2] = a barrier (not in the table -> MISS), rb[3] = TA */
  rb[2] = 0x7777000000ULL; rb[3] = BASE + 0x10000;
  msg(m, BASE + 0x50000, 4); printf("cap2 %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 16, objs, 4, 200));
  /* publish 3: TA beyond MaxTa -> skipped */
  msg(m, BASE + 0x50000, 5); printf("cap3 %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 16, objs, 4, 300));
  /* 3D */
  rb[6] = BASE + 0x20000; msg(m, BASE + 0x60000, 7); printf("cap4 %d\n", AdmissionWicCapture(&s, 5, 1, m, rb, 16, objs, 4, 400));
  /* drop: no slot left after raising the limits */
  s.MaxTa = 100; s.Max3d = 100;
  msg(m, BASE + 0x50000, 6); printf("cap5 %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 16, objs, 4, 500));
  msg(m, BASE + 0x50000, 7); printf("cap6 %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 16, objs, 4, 600));
  /* compute pipe: limit 0 -> skipped; pipe 3 is refused as bad input */
  printf("cap7 %d\n", AdmissionWicCapture(&s, 6, 2, m, rb, 16, objs, 4, 700));
  printf("cap8 %d\n", AdmissionWicCapture(&s, 6, 3, m, rb, 16, objs, 4, 700));
  AdmissionWicKick(&s, 4, 100); AdmissionWicKick(&s, 5, 150);
  printf("counts ta %u d3 %u drops %u skipped %u misses %u kicks %u next %u\n", s.CapturedTa, s.Captured3d, s.Drops,
         s.Skipped, s.Misses, s.KickCount, s.NextSlot);
  f = fopen(argv[1], "wb");
  for (i = 0; i < 8; ++i) {
    unsigned n = AdmissionWicReadSlot(&s, i, out, ADMISSION_WIC_SLOT_BYTES);
    if (n) { if (n > ADMISSION_WIC_SLOT_BYTES) return 9; fwrite(out, 1, n, f); }
    printf("slot %u used %u\n", i, n);
  }
  fclose(f);
  for (i = 0; i < 2; ++i) printf("kick %u %u\n", kicks[i].TUs, kicks[i].Kick);
  return 0;
}
'''


def build_and_run(tmp):
    src = pathlib.Path(tmp) / "t.c"
    exe = pathlib.Path(tmp) / "t"
    src.write_text(C)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                    "-I", str(INC), str(src), "-o", str(exe)], check=True, capture_output=True)
    recs = pathlib.Path(tmp) / "recs.bin"
    out = subprocess.run([str(exe), str(recs)], check=True, capture_output=True, text=True).stdout
    return out, recs.read_bytes()


class WicDumpCore(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp()
        cls.out, cls.recs = build_and_run(cls.tmp)

    def test_results_and_counters(self):
        o = self.out
        for line in ("lowobj 0", "cap1 1", "cap2 1", "cap3 0", "cap4 1", "cap5 1", "cap6 -1", "cap7 0", "cap8 0",
                     "counts ta 3 d3 1 drops 1 skipped 2 misses 2 kicks 2 next 5", "kick 100 4", "kick 150 5"):
            self.assertIn(line, o)
        self.assertIn("slot 4 used 0", o)   # never written beyond Slots
        # cap5 follows the skipped cap3 (head 5 tracked while skipped): one entry rb[5] = 0, not in the table -> MISS
        self.assertIn("slot 3 used 112", o)

    def wic_file(self):
        hdr = json.dumps({"chan_layout": "v13", "msg_layout": "v13", "va_ranges": [["0x1500000000", "0x15ffffffff"]]}).encode()
        p = pathlib.Path(self.tmp) / "ours.wic"
        p.write_bytes(b"WIC1" + struct.pack("<III", 1, len(hdr), 0) + hdr + self.recs)
        return w.read(str(p))

    def test_records_decode(self):
        hdr, recs = self.wic_file()
        kinds = [(r["kind"], r["ring"], r["item"]) for r in recs]
        # slot 0: MSG + WI(TA rb[1]) + SUBs
        self.assertEqual(kinds[0], ("MSG", 4, 0))
        self.assertEqual(recs[1]["kind"], "WI")
        self.assertEqual(recs[1]["va"], 0x1503810000)
        self.assertEqual(len(recs[1]["data"]), 1564)
        subs0 = [r for r in recs if r["item"] == 0 and r["kind"] == "SUB"]
        # microsequence +0x40 and BM, BM once (dup), never itself, never outside / unmapped pointers
        self.assertEqual(sorted(hex(r["va"]) for r in subs0), ["0x1503830040", "0x1503840000"])
        self.assertEqual(len([r for r in subs0 if r["va"] == 0x1503840000][0]["data"]), 188)
        self.assertTrue(all(b"\xee" * 8 not in r["data"] for r in recs))
        # slot 1: two work items, the first not in the table -> MISS without payload
        it1 = [r["kind"] for r in recs if r["item"] == 1]
        self.assertEqual(it1[:3], ["MSG", "MISS", "WI"])
        # 3D: SUB_MAX bound
        subs3 = [r for r in recs if r["item"] == 2 and r["kind"] == "SUB"]
        self.assertEqual(len(subs3), 24)
        self.assertTrue(all(len(r["data"]) == 0x200 for r in subs3))
        self.assertEqual(w.decode_msg(hdr, recs[0]["data"])["cq"], 0x1503850000)


BACKEND = ROOT / "drivers/apple-agx/render-admission/src/backend_platform_windows.c"
PROBE_H = ROOT / "drivers/apple-agx/windows/icd/agx_d3d12_probe_wicdump.h"
PROBE_C = ROOT / "drivers/apple-agx/windows/icd/agx_d3d12_probe.c"


def body(text, name):
    start = text.index(name)
    start = text.index("{", start)
    depth, pos = 1, start + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(text[pos], 0)
        pos += 1
    return text[start:pos]


class Wiring(unittest.TestCase):
    """Receipt-only contract in the KMD: absent switch = unchanged publish path, no allocation on it."""
    def setUp(self):
        self.k = BACKEND.read_text()

    def test_switch_read_outside_the_depth2_model_block(self):
        i = self.k.index('L"Wom1WorkItemDump"')
        self.assertLess(i, self.k.index("  runtime->ManagerSlots ="))

    def test_publish_path_guarded_and_allocation_free(self):
        door = body(self.k, "static APPLE_AGX_BACKEND_BOOL AdmissionTransportDoorbell(")
        self.assertIn("if (InterlockedCompareExchange(&runtime->WicArmed, 0, 0) != 0)\n    AdmissionWicDoorbell(runtime, Doorbell);", door)
        self.assertLess(door.index("AdmissionWicDoorbell"), door.index("message = AppleAgxRtkitDoorbell(Doorbell);"))
        cap = body(self.k, "static VOID AdmissionWicDoorbell(")
        for bad in ("ExAllocatePool", "ExFreePool", "KeWaitFor", "KeDelayExecutionThread", "KeAcquireSpinLock"):
            self.assertNotIn(bad, cap)
        self.assertEqual(self.k.count("AdmissionWicNotePid(runtime,"), 2)
        for site in ("result = AppleAgxBackendRuntimeSubmitSuccessor(&runtime->Backend, &submission);",
                     "result = AppleAgxBackendRuntimeSubmit(&runtime->Backend, &submission);"):
            before = self.k[:self.k.index(site)]
            self.assertIn("AdmissionWicNotePid(", before[-400:])

    def test_escape_switch_first_and_free_at_stop(self):
        esc = body(self.k, "static NTSTATUS AdmissionWicEscape(")
        self.assertLess(esc.index("if (!runtime->WicSwitch && runtime->Wic.Buffer == NULL)"), esc.index("switch (query->Command)"))
        self.assertLess(esc.index("if (!runtime->WicSwitch && runtime->Wic.Buffer == NULL)"), esc.index("ExAllocatePool2"))
        # the device value is re-read at every call (no device restart in the kit)
        self.assertLess(esc.index('runtime->WicSwitch = AdmissionPlatformSwitchEnabled(context, L"Wom1WorkItemDump");'),
                        esc.index("if (!runtime->WicSwitch && runtime->Wic.Buffer == NULL)"))
        ts = body(self.k, "NTSTATUS AdmissionPlatformGpuTimestampEscape(")
        self.assertIn("sizeof(ADMISSION_WIC_QUERY)", ts)
        stop = body(self.k, "NTSTATUS AdmissionPlatformRuntimeStop(")
        self.assertLess(stop.index("AdmissionWicFree(runtime);"), stop.index("ExFreePoolWithTag(runtime"))
        self.assertIn("C_ASSERT(sizeof(ADMISSION_WIC_QUERY) != sizeof(ADMISSION_GPU_COMPLETION_QUERY));", self.k)

    def test_probe_step_wired(self):
        c = PROBE_C.read_text()
        self.assertIn('#include "agx_d3d12_probe_wicdump.h"', c)
        self.assertIn('{"WICDUMP", wicdump},', c)

    def test_probe_query_mirrors_kmd_query(self):
        k = (INC / "render_wic_dump.h").read_text()
        kq = k[k.index("typedef struct _ADMISSION_WIC_QUERY {"):k.index("} ADMISSION_WIC_QUERY;")]
        pq = PROBE_H.read_text()
        pq = pq[pq.index("typedef struct _WICQ {"):pq.index("} WICQ;")]
        fields = lambda t: [ln.strip() for ln in t.splitlines()[1:] if ln.strip()]
        norm = lambda v: [x.replace("ADMISSION_WIC_QUERY_DATA", "D").replace("WICQ_DATA", "D") for x in v]
        self.assertEqual(norm(fields(kq)), norm(fields(pq)))
        self.assertIn("#define ADMISSION_WIC_QUERY_DATA ADMISSION_WIC_SLOT_BYTES", k)
        self.assertIn("#define ADMISSION_WIC_SLOT_BYTES 0x6000u", k)
        self.assertIn("#define WICQ_DATA 0x6000u", PROBE_H.read_text())
        for name, val in (("STATUS", 0), ("ARM", 1), ("READ_SLOT", 2), ("READ_KICKS", 3), ("FREE", 4)):
            self.assertIn(f"#define ADMISSION_WIC_CMD_{name} {val}u", k)
            self.assertIn(f"#define WICQ_{name} {val}u", PROBE_H.read_text())


ALIGN_C = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ADMISSION_WIC_INC(p) __atomic_add_fetch((p), 1u, __ATOMIC_SEQ_CST)
#define ADMISSION_WIC_STORE(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define ADMISSION_WIC_LOAD(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)
#include "render_wic_dump.h"
#define BASE 0x1503800000ULL
static unsigned char ta[1564], d3[2420], msta[4096], ms3d[4096], other[4096];
static void put64(unsigned char *p, unsigned long long v) { memcpy(p, &v, 8); }
int main(int argc, char **argv) {
  static ADMISSION_WIC_STATE s; static unsigned used[4]; static ADMISSION_WIC_KICK kicks[16];
  ADMISSION_WIC_OBJECT objs[5]; unsigned long long rb[8] = {0}; unsigned char m[0x30] = {0}; unsigned i, head;
  unsigned char *buf = calloc(4, ADMISSION_WIC_SLOT_BYTES), *out = malloc(ADMISSION_WIC_SLOT_BYTES); FILE *f;
  (void)argc;
  printf("flags %u %u %u %u\n", AdmissionWicObjectFlags("GPUMicroSequence"), AdmissionWicObjectFlags("WorkCommandTA"),
         AdmissionWicObjectFlags("GPUMicro"), AdmissionWicObjectFlags(0));
  for (i = 0; i < sizeof(msta); ++i) { msta[i] = 0x11; ms3d[i] = 0x33; other[i] = 0x77; }
  objs[0] = (ADMISSION_WIC_OBJECT){BASE + 0x10000, ta, sizeof(ta), 0};
  objs[1] = (ADMISSION_WIC_OBJECT){BASE + 0x20000, d3, sizeof(d3), 0};
  objs[2] = (ADMISSION_WIC_OBJECT){BASE + 0x30000, msta, sizeof(msta), AdmissionWicObjectFlags("GPUMicroSequence")};
  objs[3] = (ADMISSION_WIC_OBJECT){BASE + 0x40000, ms3d, sizeof(ms3d), AdmissionWicObjectFlags("GPUMicroSequence")};
  objs[4] = (ADMISSION_WIC_OBJECT){BASE + 0x50000, other, sizeof(other), 0};
  /* EXP2992 layout: WorkCommandTA +0x474 and WorkCommand3D +0x14 (4 mod 8) hold the microsequence pointers */
  put64(ta + 0x474, BASE + 0x30000); put64(ta + 0x50, BASE + 0x50000);
  put64(d3 + 0x14, BASE + 0x40000); put64(d3 + 0x20, BASE + 0x50000);
  s.Slots = 4; s.MaxTa = 1; s.Max3d = 1; s.Buffer = buf; s.SlotUsed = used; s.Kicks = kicks;
  rb[1] = BASE + 0x10000; head = 2; memcpy(m + 12, &head, 4);
  printf("ta %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 8, objs, 5, 10));
  rb[3] = BASE + 0x20000; head = 4; memcpy(m + 12, &head, 4);
  printf("d3 %d\n", AdmissionWicCapture(&s, 5, 1, m, rb, 8, objs, 5, 20));
  /* EXP2993: one TA publish adds two entries, a barrier sidecar whose 30 pointees alone exceed the budget, then the TA work command;
   * the TA microsequence must still be captured (the 24-pointee budget is shared by the slot) */
  for (i = 0; i < 30; ++i) put64(other + 0x100 + 8 * i, BASE + 0x50200 + 0x10 * i);
  s.MaxTa = 2; rb[4] = BASE + 0x50100; rb[5] = BASE + 0x10000; head = 6; memcpy(m + 12, &head, 4);
  s.PrevHead[0] = 4;
  printf("ta2 %d\n", AdmissionWicCapture(&s, 4, 0, m, rb, 8, objs, 5, 30));
  f = fopen(argv[1], "wb");
  for (i = 0; i < 4; ++i) { unsigned n = AdmissionWicReadSlot(&s, i, out, ADMISSION_WIC_SLOT_BYTES); if (n) fwrite(out, 1, n, f); }
  fclose(f);
  return 0;
}
"""


class WicDumpAlignment(unittest.TestCase):
    """EXP2992: the microsequence pointers sit at 4-mod-8 offsets of the work commands; they must be captured, with the
    big budget, after the 8-aligned pointees (so the existing SUB order and budget are unchanged)."""
    def test_unaligned_microsequence_pointers(self):
        tmp = tempfile.mkdtemp()
        src = pathlib.Path(tmp) / "a.c"; exe = pathlib.Path(tmp) / "a"; rec = pathlib.Path(tmp) / "r.bin"
        src.write_text(ALIGN_C)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                        "-fsanitize=address,undefined", "-I", str(INC), str(src), "-o", str(exe)], check=True,
                       capture_output=True)
        out = subprocess.run([str(exe), str(rec)], check=True, capture_output=True, text=True).stdout
        self.assertIn("flags 1 0 0 0", out)
        self.assertIn("ta 1", out)
        self.assertIn("d3 1", out)
        self.assertIn("ta2 1", out)
        hdr = json.dumps({"chan_layout": "v13", "msg_layout": "v13", "va_ranges": [["0x1500000000", "0x15ffffffff"]]}).encode()
        p = pathlib.Path(tmp) / "a.wic"
        p.write_bytes(b"WIC1" + struct.pack("<III", 1, len(hdr), 0) + hdr + rec.read_bytes())
        _, recs = w.read(str(p))
        for item, micro, fill in ((0, 0x1503830000, 0x11), (1, 0x1503840000, 0x33)):
            subs = [r for r in recs if r["item"] == item and r["kind"] == "SUB"]
            self.assertEqual([r["va"] for r in subs], [micro, 0x1503850000])   # microsequence object first (EXP2993)
            self.assertEqual(len(subs[1]["data"]), 0x200)
            self.assertEqual(len(subs[0]["data"]), 0x800)
            self.assertEqual(subs[0]["data"], bytes([fill]) * 0x800)
        subs2 = [r for r in recs if r["item"] == 2 and r["kind"] == "SUB"]
        self.assertEqual(len(subs2), 24)                                  # budget exhausted by the sidecar ...
        self.assertIn(0x1503830000, [r["va"] for r in subs2])             # ... yet the TA microsequence is there
        self.assertEqual(len([r for r in subs2 if r["va"] == 0x1503830000][0]["data"]), 0x800)

    def test_backend_flags_template_microsequences(self):
        cap = body(BACKEND.read_text(), "static VOID AdmissionWicDoorbell(")
        self.assertIn("AdmissionWicObjectFlags(layouts[index].Name)", cap)
        self.assertIn("index < layoutCount", cap)


if __name__ == "__main__":
    unittest.main()
