"""T8 E4 (EXP3179 R5): the UMD Submit event that keys dispatches to jobs.

Real bugs these invariants catch:
- a Submit event whose fields drift from tools/agx_etw_schema.py SUBMIT;
- a pfnSubmitCommandCb call without its Submit event (the split arm's
  before-flushes, a touch, a failed call): the decoder's 1:1 alignment of
  UMD submits with KMD JobDone events would then shift by one;
- the QPC taken after the call (it must precede the KMD's Submit stamp), or
  the event written while only the JobTiming keyword listens;
- the wrong kind (a compute envelope reported as render) or the wrong
  context/sequence, which the decoder's checks depend on.
"""
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers" / "apple-agx" / "render-admission" / "umd" / "src"
UMD = (SRC / "umd.c").read_text()
GPUVA = (SRC / "umd_gpuva_windows.c").read_text()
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


HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
typedef void VOID; typedef unsigned int UINT; typedef long long LONG64;
typedef unsigned long long UINT64; typedef unsigned char UCHAR; typedef unsigned long ULONG_PTR;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef struct { void *KernelContext; } ADMISSION_UMD_DEVICE;
static unsigned long long enabled_keywords;
static int events;
static long long now = 777;
static LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 x, LONG64 c) {
  LONG64 o = *p; if (o == c) *p = x; return o; }
static LONG64 InterlockedExchange64(volatile LONG64 *p, LONG64 x) { LONG64 o = *p; *p = x; return o; }
static void QueryPerformanceCounter(LARGE_INTEGER *q) { q->QuadPart = now; }
static int TraceLoggingProviderEnabled(int p, UCHAR l, UINT64 k) {
  (void)p; assert(l == 5u); return (enabled_keywords & k) != 0;
}
static int compute_private;
static int AppleAgxG4IsCompute(const void *d, unsigned int b) { (void)d; (void)b; return compute_private; }
static int AdmissionUmdEtwProvider;
static void field(const char *n, UINT64 v) { printf("F %s %llu\n", n, v); }
#define TraceLoggingLevel(l) ((void)(l))
#define TraceLoggingKeyword(k) printf("K %llu\n", (unsigned long long)(k))
#define TraceLoggingUInt32(v, n) field(n, (UINT64)(v))
#define TraceLoggingUInt64(v, n) field(n, (UINT64)(v))
#define TraceLoggingWrite(p, name, ...) do { (void)(p); printf("E %s\n", name); __VA_ARGS__; ++events; } while (0)
DEFINES
static volatile LONG64 AdmissionUmdEtwRecorded;
BODY
int main(void) {
  ADMISSION_UMD_DEVICE device = {(void *)0x1234};
  const char priv[24] = {0};
  enabled_keywords = 0x1;  /* JobTiming only (K1 runs A/B) */
  assert(AdmissionUmdEtwSubmitBegin() == 0ull);
  AdmissionUmdEtwSubmit(0ull, &device, 5u, 0u, 0, 72u, priv, 24u);
  assert(events == 0);
  enabled_keywords = 0x3;
  const unsigned long long begin = AdmissionUmdEtwSubmitBegin();
  assert(begin == 777ull);
  now = 999;  /* the call takes time: the event keeps the QPC before it */
  AdmissionUmdEtwDispatchRecorded(41ull);
  AdmissionUmdEtwDispatchRecorded(0ull);  /* keyword was off at the Dispatch: keeps 41 */
  compute_private = 1;
  AdmissionUmdEtwSubmit(begin, &device, 6u, 0u, 0, 72u, priv, 24u);
  compute_private = 0;
  AdmissionUmdEtwSubmit(begin, &device, 7u, 0u, (long)0x887a0005, 280u, priv, 24u);
  compute_private = 1;
  AdmissionUmdEtwSubmit(begin, &device, 8u, 1u, 0, 4u, priv, 8u);  /* touch wins */
  AdmissionUmdEtwSubmit(begin, NULL, 9u, 0u, 0, 72u, priv, 24u);
  assert(events == 3);
  printf("SUBMIT_OK\n");
  return 0;
}
"""


class SubmitEventTests(unittest.TestCase):
    def test_fields_are_the_schema(self):
        body = function(UMD, "void AdmissionUmdEtwSubmit(")
        fields = re.findall(r'TraceLogging(UInt32|UInt64)\([^"]*"(\w+)"\)', body)
        self.assertEqual([(n, "u32" if m == "UInt32" else "u64") for m, n in fields],
                         list(schema.SUBMIT))
        self.assertIn('TraceLoggingWrite(AdmissionUmdEtwProvider, "Submit"', body)
        self.assertIn("TraceLoggingKeyword(ADMISSION_UMD_ETW_KEYWORD_DISPATCH)", body)
        for name in ("RENDER", "COMPUTE", "TOUCH"):
            self.assertIn("#define ADMISSION_UMD_SUBMIT_KIND_%s %du" % (name, getattr(schema, "SUBMIT_KIND_" + name)),
                          UMD)
        self.assertEqual(schema.SCHEMA_VERSION, 2)

    def test_event_on_the_real_code(self):
        begin = function(UMD, "unsigned long long AdmissionUmdEtwSubmitBegin(")
        recorded = function(UMD, "VOID AdmissionUmdEtwDispatchRecorded(")
        body = function(UMD, "void AdmissionUmdEtwSubmit(")
        defines = "\n".join(re.findall(r"#define ADMISSION_UMD_\w+ [^\n]+", UMD))
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "h.c"
            exe = pathlib.Path(tmp) / "h"
            src.write_text(HARNESS.replace("DEFINES", defines).replace("BODY", recorded + "\n" + begin + "\n" + body))
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fsanitize=address,undefined", str(src), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("SUBMIT_OK", out.stdout)
        rows = re.findall(r"^F (\w+) (\d+)$", out.stdout, re.M)
        n = len(schema.SUBMIT)
        events = [dict(rows[i:i + n]) for i in range(0, len(rows), n)]
        self.assertEqual(len(events), 3)
        self.assertEqual(events[0], dict(Sequence="6", Context=str(0x1234), Kind="1", Status="0",
                                         CommandBytes="72", PrivateBytes="24", Recorded="41", Qpc="777"))
        self.assertEqual(events[1]["Kind"], "0")
        self.assertEqual(events[1]["Status"], str(0x887a0005))
        self.assertEqual(events[2]["Kind"], "2")
        self.assertIn("K 2", out.stdout)


class SubmitWiringTests(unittest.TestCase):
    """Every pfnSubmitCommandCb call of the UMD is bracketed by the event."""

    def calls(self):
        return [m.start() for m in re.finditer(r"KernelCallbacks->pfnSubmitCommandCb\(", GPUVA)]

    def test_every_submit_call_is_in_gpuva_and_wired(self):
        for path in SRC.glob("*.c*"):
            if path.name == "umd_gpuva_windows.c":
                continue
            self.assertNotRegex(path.read_text(errors="ignore"), r"pfnSubmitCommandCb\(",
                                "%s submits without the E4 event" % path.name)
        self.assertEqual(len(self.calls()), 2)
        for head, touch, status in (("static int touch_device(", "1u", "hr"),
                                    ("static int submit(void *context,", "0u", "submit_result")):
            body = function(GPUVA, head)
            begin = body.index("AdmissionUmdEtwSubmitBegin()")
            call = body.index("KernelCallbacks->pfnSubmitCommandCb(")
            event = body.index("AdmissionUmdEtwSubmit(etw_submit")
            self.assertLess(begin, call)
            self.assertLess(call, event)
            self.assertEqual(body.count("AdmissionUmdEtwSubmit(etw_submit"), 1)
            self.assertNotRegex(body[call:event], r"\breturn\b")
            args = re.sub(r"\s+", "", body[event:body.index(";", event)])
            self.assertTrue(args.startswith("AdmissionUmdEtwSubmit(etw_submit,device,request.RenderCBSequence,%s,%s,"
                                            % (touch, status)), args)

    def test_every_link_target_defines_the_event(self):
        """Package 3076 try 1: the x86 ICD links umd_gpuva_windows.c without umd.c
        (lld-link: undefined symbol _AdmissionUmdEtwSubmitBegin). Every build file that
        compiles the submit path compiles exactly one of umd.c / umd_etw_off.c."""
        files = [p for p in (ROOT / "drivers").rglob("*") if p.suffix in (".ps1", ".vcxproj") and
                 "umd_gpuva_windows.c" in p.read_text(errors="ignore")]
        self.assertGreaterEqual(len(files), 6)
        for path in files:
            text = path.read_text(errors="ignore")
            real = bool(re.search(r"src\\umd\.c\b", text))
            off = "umd_etw_off.c" in text
            self.assertTrue(real != off, "%s: umd.c=%s umd_etw_off.c=%s" % (path.relative_to(ROOT), real, off))
        off = (SRC / "umd_etw_off.c").read_text()
        self.assertIn("unsigned long long AdmissionUmdEtwSubmitBegin(void) { return 0; }", off)
        self.assertNotIn("TraceLogging", off)

    def test_batch_event_names_the_submitted_private_data(self):
        body = function(GPUVA, "static int submit(void *context,")
        event = body.index("AdmissionUmdEtwSubmit(etw_submit")
        args = re.sub(r"\s+", "", body[event:body.index(";", event)])
        self.assertTrue(args.endswith("bytes,private_data,private_bytes)"), args)
        self.assertIn("request.pPrivateDriverData = (void *)private_data;", body)


if __name__ == "__main__":
    unittest.main()
