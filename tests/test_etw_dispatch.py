"""T8 (architect 2026-12-09): per-dispatch identity and the split arm.

Real bugs these invariants catch:
- a Dispatch event whose fields drift from tools/agx_etw_schema.py, that
  carries the wrong shader hash, grid or threadgroup size, or reports a GPU-
  written (indirect) grid as a direct one;
- per-dispatch events written while only the JobTiming keyword listens (they
  would load runs A/B of K1 with ~185 events per frame);
- the split arm changing behaviour without the switch, splitting only before
  a dispatch (a following draw would absorb it as a render prelude, so its
  JobDone would not time the dispatch alone), or the event preceding the
  split (its job would start after the event);
- a malformed SPLIT_TAGS value turning the arm on.
"""
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
UMD = (ROOT / "drivers" / "apple-agx" / "render-admission" / "umd" / "src" / "umd.c").read_text()
DDI = (ROOT / "drivers" / "apple-agx" / "d3d12" / "agx_d3d12_ddi.cpp").read_text()
sys.path.insert(0, str(ROOT / "tools"))
import agx_etw_schema as schema  # noqa: E402


def function(source, head):
    start = source.index(head)
    brace = source.index("{", source.index(")", start))
    depth, index = 1, brace + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[start:index]


EVENT_HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
typedef void VOID; typedef unsigned int UINT; typedef long long LONG64;
typedef unsigned long long UINT64; typedef unsigned char UCHAR;
typedef union { long long QuadPart; } LARGE_INTEGER;
static unsigned long long enabled_keywords;
static int events;
static LONG64 InterlockedIncrement64(volatile LONG64 *p) { return ++*p; }
static void QueryPerformanceCounter(LARGE_INTEGER *q) { q->QuadPart = 777; }
static int TraceLoggingProviderEnabled(int p, UCHAR l, UINT64 k) {
  (void)p; assert(l == 5u); return (enabled_keywords & k) != 0;
}
static int AdmissionUmdEtwProvider;
static void field(const char *n, UINT64 v) { printf("F %s %llu\n", n, v); }
#define TraceLoggingLevel(l) ((void)(l))
#define TraceLoggingKeyword(k) printf("K %llu\n", (unsigned long long)(k))
#define TraceLoggingUInt32(v, n) field(n, (UINT64)(v))
#define TraceLoggingUInt64(v, n) field(n, (UINT64)(v))
#define TraceLoggingWrite(p, name, ...) do { (void)(p); printf("E %s\n", name); __VA_ARGS__; ++events; } while (0)
DEFINES
static volatile LONG64 AdmissionUmdEtwDispatches;
BODY
int main(void) {
  const UINT groups[3] = {160u, 90u, 1u}, threads[3] = {8u, 8u, 1u};
  enabled_keywords = 0x1;  /* JobTiming only (K1 runs A/B) */
  assert(AdmissionUmdEtwDispatch(0xabcdu, groups, threads, 0u, 0ull, 0u) == 0u);
  assert(events == 0 && AdmissionUmdEtwDispatches == 0);
  enabled_keywords = 0x3;
  assert(AdmissionUmdEtwDispatch(0xabcdu, groups, threads, 0u, 0ull, 1u) == 1u);
  assert(AdmissionUmdEtwDispatch(0x1234u, groups, threads, 1u, 48ull, 1u) == 2u);
  assert(AdmissionUmdEtwDispatch(0x1234u, NULL, threads, 1u, 48ull, 1u) == 0u);
  assert(events == 2);
  printf("DISPATCH_OK\n");
  return 0;
}
"""


class DispatchEventTests(unittest.TestCase):
    def test_fields_are_the_schema(self):
        body = function(UMD, "UINT64 AdmissionUmdEtwDispatch(")
        fields = re.findall(r'TraceLogging(UInt32|UInt64)\([^"]*"(\w+)"\)', body)
        self.assertEqual([(n, "u32" if m == "UInt32" else "u64") for m, n in fields],
                         list(schema.DISPATCH))
        self.assertIn('TraceLoggingWrite(AdmissionUmdEtwProvider, "Dispatch"', body)
        self.assertIn("#define ADMISSION_UMD_ETW_KEYWORD_DISPATCH 0x%xull" % schema.KEYWORD_DISPATCH, UMD)
        self.assertIn("TraceLoggingKeyword(ADMISSION_UMD_ETW_KEYWORD_DISPATCH)", body)

    def test_event_on_the_real_code(self):
        body = function(UMD, "UINT64 AdmissionUmdEtwDispatch(")
        defines = "\n".join(re.findall(r"#define ADMISSION_UMD_\w+ [^\n]+", UMD))
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "h.c"
            exe = pathlib.Path(tmp) / "h"
            src.write_text(EVENT_HARNESS.replace("DEFINES", defines).replace("BODY", body))
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fsanitize=address,undefined", str(src), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("DISPATCH_OK", out.stdout)
        rows = re.findall(r"^F (\w+) (\d+)$", out.stdout, re.M)
        first = dict(rows[:len(schema.DISPATCH)])
        second = dict(rows[len(schema.DISPATCH):])
        self.assertEqual(first, dict(Sequence="1", ShaderHash=str(0xabcd), GroupsX="160", GroupsY="90",
                                     GroupsZ="1", ThreadsX="8", ThreadsY="8", ThreadsZ="1", Indirect="0",
                                     IndirectOffset="0", Split="1", Qpc="777"))
        self.assertEqual(second["Sequence"], "2")
        self.assertEqual(second["Indirect"], "1")
        self.assertEqual(second["IndirectOffset"], "48")
        self.assertIn("K 2", out.stdout)


class SplitArmTests(unittest.TestCase):
    def replay(self):
        return function(DDI, "static __declspec(noinline) HRESULT ReplayDispatch(")

    def test_switch_is_exactly_all_and_tags_keep_their_meaning(self):
        read = function(DDI, "static void ReadSplitTags(")
        self.assertIn('g_split_all = n == 3 && strcmp(text, "all") == 0;', read)
        self.assertIn("if (!g_split_all && n && n < sizeof(text))", read)
        before = function(DDI, "static bool SplitBeforeTag(")
        self.assertRegex(before, r"if \(g_split_all\) return true;\s*for \(UINT i = 0; i < g_split_count; \+\+i\)\s*"
                                 r"if \(g_split_tags\[i\] == tag\) return true;\s*return false;")
        self.assertIn("return g_split_all;", function(DDI, "static bool SplitAllDispatches("))
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_SPLIT_TAGS"', read)

    def test_split_before_event_dispatch_split_after(self):
        body = self.replay()
        split_before = body.index("if (split) {\n        AgxD3d12OwnerSplitBatch(owner);")
        event = body.index("AdmissionUmdEtwDispatch(")
        dispatch = body.index("const HRESULT hr = AgxD3d12OwnerDispatch(")
        split_after = body.index("if (SplitAllDispatches()) AgxD3d12OwnerSplitBatch(owner);")
        recorded = body.index("AdmissionUmdEtwDispatchRecorded(etw_sequence);")
        self.assertLess(split_before, event)
        self.assertLess(event, dispatch)
        self.assertLess(dispatch, recorded)  # E4: a flush inside the dispatch call names the one before
        self.assertLess(recorded, split_after)  # E4: the split after it is the first submit naming it
        self.assertEqual(body.count("AdmissionUmdEtwDispatchRecorded("), 1)
        self.assertIn("etw_sequence = AdmissionUmdEtwDispatch(", body)
        # standing code: exactly the split before and the split after; the K48 transplant's diagnostic split-after
        # (APPLE_AGX_D3D12_SHADER_REPLACE_BUILD only, never standing) is not part of the arm
        standing = re.sub(r"#ifdef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD\n.*?#endif\n", "", body, flags=re.S)
        self.assertEqual(standing.count("AgxD3d12OwnerSplitBatch(owner)"), 2)

    def test_event_arguments(self):
        body = self.replay()
        self.assertRegex(body, r"const UINT direct\[3\] = \{indirect\.Buffer \? 0u : dispatch\.groups\[0\], "
                               r"indirect\.Buffer \? 0u : dispatch\.groups\[1\],\s*"
                               r"indirect\.Buffer \? 0u : dispatch\.groups\[2\]\};")
        self.assertRegex(body, r"etw_sequence = AdmissionUmdEtwDispatch\(dispatch\.pso->cs_tag, direct, pipeline->Block, "
                               r"indirect\.Buffer \? 1u : 0u,\s*indirect\.Buffer \? indirect\.Offset : 0ull,\s*"
                               r"etw_split\);")
        self.assertIn("UINT etw_split = SplitAllDispatches() ? 1u : split ? 2u : 0u;", body)
        self.assertEqual(schema.SPLIT_ALL, 1)
        self.assertEqual(schema.SPLIT_TAG, 2)

    def test_split_tag_parser_on_the_real_code(self):
        read = function(DDI, "static void ReadSplitTags(")
        decl = re.search(r"static volatile LONG g_split_state;.*?static bool g_split_all;", DDI, re.S).group(0)
        before = function(DDI, "static bool SplitBeforeTag(")
        every = function(DDI, "static bool SplitAllDispatches(")
        harness = r"""
#include <assert.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
typedef unsigned int UINT; typedef unsigned long DWORD; typedef long LONG;
static const char *env;
static DWORD GetEnvironmentVariableA(const char *, char *b, DWORD n) {
  if (!env) return 0; DWORD l = (DWORD)strlen(env); if (l >= n) return l + 1; memcpy(b, env, l + 1); return l; }
static LONG InterlockedExchange(volatile LONG *t, LONG v) { LONG o = *t; *t = v; return o; }
""" + decl + "\n" + read + "\n" + every + "\n" + before + r"""
static void reset(const char *e) { env = e; g_split_state = 0; g_split_count = 0; g_split_all = false; }
int main() {
  reset(nullptr); assert(!SplitAllDispatches() && !SplitBeforeTag(0x10));
  reset("10,2f"); assert(!SplitAllDispatches() && SplitBeforeTag(0x10) && SplitBeforeTag(0x2f) && !SplitBeforeTag(0x11));
  reset("all"); assert(SplitAllDispatches() && SplitBeforeTag(0x11));
  reset("ALL"); assert(!SplitAllDispatches());
  reset("all,10"); assert(!SplitAllDispatches());
  reset("allx"); assert(!SplitAllDispatches());
  std::puts("PARSE_OK");
  return 0;
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "p.cpp"
            exe = pathlib.Path(tmp) / "p"
            src.write_text(harness)
            build = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                                    "-fsanitize=address,undefined", str(src), "-o", str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            out = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("PARSE_OK", out.stdout)


class DispatchTableTests(unittest.TestCase):
    """--dispatches on a synthetic split run: three dispatches per frame."""

    HZ = 24_000_000
    MS = HZ // 1000

    def run_model(self, frames=30, split=1, extra_blit_frame=None, failed_frame=None, render_frame=None):
        sys.path.insert(0, str(ROOT / "tests"))
        import test_etw_frame_budget as fb  # the JobDone helper of T5
        import agx_etw_frame_budget as etw
        lines = ["AGX_ETL_DUMP 1\n"]
        t, fence, seq = 10 * self.HZ, 500, 0
        shaders = [(0xaaaa0001, (55, 1, 1), 0, 1.5), (0xbbbb0002, (0, 0, 0), 1, 0.4),
                   (0xcccc0003, (160, 90, 1), 0, 2.0)]
        for n in range(frames + 1):
            lines.append("EVENT {%s} FrameMark pid=7 Kind=2 Execution=%d Present=%d Qpc=%d\n" % (
                schema.UMD_PROVIDER_GUID, n, n + 1, t))
            if n == frames:
                break
            cursor = t + self.MS
            for h, g, ind, ms in shaders:
                seq += 1
                lines.append("EVENT {%s} Dispatch pid=7 Sequence=%d ShaderHash=%d GroupsX=%d GroupsY=%d "
                             "GroupsZ=%d ThreadsX=8 ThreadsY=8 ThreadsZ=1 Indirect=%d IndirectOffset=%d "
                             "Split=%d Qpc=%d\n" % (schema.UMD_PROVIDER_GUID, seq, h, g[0], g[1], g[2], ind,
                                                     48 * ind, split, cursor))
                jobs = [(ms, True)]
                if n == extra_blit_frame and h == 0xbbbb0002:
                    jobs.append((0.05, True))
                if n == render_frame and h == 0xbbbb0002:
                    jobs.append((0.3, False))  # a draw's render job in the window: not a candidate
                for k, (length, compute) in enumerate(jobs):
                    fence += 1
                    start = cursor + 100 + k * 50
                    j = dict(fence=fence, pid=7, compute=compute, umd=True,
                             failed=(n == failed_frame and h == 0xcccc0003), sub=cursor + 20 + k * 10,
                             before=cursor + 30, after=cursor + 40, start_q=start,
                             end_q=start + int(length * self.MS), isr=0, dpc=0,
                             cmp=start + int(length * self.MS) + 50)
                    if not compute:
                        j.update(ta_end=start + 10, prelude=(start, start + 5))
                    f = fb.jobdone(j)
                    lines.append("EVENT {%s} JobDone pid=7 %s\n" % (
                        schema.KMD_PROVIDER_GUID, " ".join("%s=%d" % kv for kv in f.items())))
                cursor += int(ms * self.MS) + self.MS // 2
            t += 30 * self.MS
        return etw.dispatch_table(etw.read_dump(lines), skip=0.0)

    def test_positions_and_calibration_sum(self):
        rows, summary = self.run_model()
        self.assertEqual(summary["dispatches"], 90)
        self.assertEqual(summary["timed"], 90)
        self.assertEqual(summary["dispatches_per_frame"], 3)
        pos = summary["positions"]
        self.assertEqual([p["shader_hash"] for p in pos], ["aaaa0001", "bbbb0002", "cccc0003"])
        self.assertAlmostEqual(pos[0]["gpu_ms"], 1.5, places=3)
        self.assertAlmostEqual(pos[2]["gpu_ms"], 2.0, places=3)
        self.assertEqual(pos[1]["groups"], "0x0x0")
        self.assertEqual(pos[1]["indirect"], 1)
        self.assertEqual(pos[2]["threads"], "8x8x1")
        self.assertAlmostEqual(summary["frame_timed_sum_ms"], 3.9, places=3)

    def test_ambiguous_failed_and_unsplit_are_untimed(self):
        rows, summary = self.run_model(extra_blit_frame=4, failed_frame=7)
        self.assertEqual(summary["untimed"], {"several_jobs": 1, "failed": 1})
        bad = [r for r in rows if r["gpu_ms"] is None]
        self.assertEqual(sorted((r["frame"], r["shader_hash"]) for r in bad),
                         [(4, "bbbb0002"), (7, "cccc0003")])
        rows, summary = self.run_model(split=0)
        self.assertEqual(summary["timed"], 0)
        self.assertEqual(summary["untimed"], {"not_split": 90})
        self.assertEqual(summary["dispatches_per_frame"], 3)  # identity still there
        # a SPLIT_TAGS split only ends the batch before: the job may hold more
        rows, summary = self.run_model(split=2)
        self.assertEqual(summary["untimed"], {"not_split": 90})

    def test_render_jobs_are_not_candidates(self):
        rows, summary = self.run_model(render_frame=5)
        self.assertEqual(summary["timed"], 90)
        self.assertEqual(summary["untimed"], {})


if __name__ == "__main__":
    unittest.main()
