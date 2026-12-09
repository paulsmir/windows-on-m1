"""T4 (gpu-line-etw-provider-plan.md): E2 FrameMark from the UMD.

Real bugs these invariants catch:
- a UMD provider GUID that is not the name hash of "AppleAgx.Umd", or a
  field list that drifts from tools/agx_etw_schema.py;
- counters that do not split two executions inside one present interval,
  advance while no session listens, or restart per device;
- a provider left registered when the DLL unloads (Learn: a crash is likely);
- a present mark for a refused present.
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
sys.path.insert(0, str(ROOT / "tests"))
import agx_etw_schema as schema  # noqa: E402
from test_etw_provider_contract import etw_name_guid  # noqa: E402


def function(source, head):
    start = source.index(head)
    brace = source.index("{", start)
    depth, index = 1, brace + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[start:index]


HARNESS = r"""
#include <assert.h>
#include <stdio.h>
typedef void VOID; typedef unsigned int UINT; typedef long long LONG64;
typedef unsigned long long UINT64; typedef unsigned char UCHAR;
typedef union { long long QuadPart; } LARGE_INTEGER;
static int enabled, events;
static long long clock_now = 1000;
static long long kind_seen[16], exec_seen[16], present_seen[16];
static LONG64 InterlockedIncrement64(volatile LONG64 *p) { return ++*p; }
static LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 x, LONG64 c) {
  LONG64 o = *p; if (o == c) *p = x; return o;
}
static void QueryPerformanceCounter(LARGE_INTEGER *q) { q->QuadPart = ++clock_now; }
static int TraceLoggingProviderEnabled(int p, UCHAR l, UINT64 k) {
  (void)p; assert(l == 5u && k == 1u); return enabled;
}
static int AdmissionUmdEtwProvider;
static void field(const char *n, UINT64 v) {
  if (n[0] == 'K') kind_seen[events] = (long long)v;
  if (n[0] == 'E') exec_seen[events] = (long long)v;
  if (n[0] == 'P') present_seen[events] = (long long)v;
  if (n[0] == 'Q') { assert((long long)v == clock_now); printf("F %s\n", n); }
  else printf("F %s\n", n);
}
#define TraceLoggingLevel(l) ((void)(l))
#define TraceLoggingKeyword(k) ((void)(k))
#define TraceLoggingUInt32(v, n) field(n, (UINT64)(v))
#define TraceLoggingUInt64(v, n) field(n, (UINT64)(v))
#define TraceLoggingWrite(p, name, ...) do { (void)(p); assert(name[0] == 'F'); __VA_ARGS__; ++events; } while (0)
DEFINES
static volatile LONG64 AdmissionUmdEtwExecutions, AdmissionUmdEtwPresents;
BODY
int main(void) {
  /* no session: nothing written, nothing counted */
  AdmissionUmdEtwFrameMark(1u); AdmissionUmdEtwFrameMark(2u);
  assert(events == 0 && AdmissionUmdEtwExecutions == 0 && AdmissionUmdEtwPresents == 0);
  enabled = 1;
  /* two executions per present split; a second device shares the counters */
  AdmissionUmdEtwFrameMark(1u); AdmissionUmdEtwFrameMark(1u);
  AdmissionUmdEtwFrameMark(2u); AdmissionUmdEtwFrameMark(1u);
  AdmissionUmdEtwFrameMark(2u);
  AdmissionUmdEtwFrameMark(7u);
  assert(events == 5);
  { static const long long k[] = {1,1,2,1,2}, e[] = {1,2,2,3,3}, p[] = {0,0,1,1,2};
    int i; for (i = 0; i < 5; ++i)
      assert(kind_seen[i] == k[i] && exec_seen[i] == e[i] && present_seen[i] == p[i]); }
  printf("FRAME_OK\n");
  return 0;
}
"""


class FrameMarkTests(unittest.TestCase):
    def test_provider_guid_and_fields(self):
        self.assertEqual(str(etw_name_guid(schema.UMD_PROVIDER_NAME)), schema.UMD_PROVIDER_GUID)
        tup = re.search(r'TRACELOGGING_DEFINE_PROVIDER\(AdmissionUmdEtwProvider, "AppleAgx\.Umd",'
                        r'\s*\(([^)]*)\)\)', UMD).group(1)
        values = [int(v, 16) for v in tup.replace(" ", "").replace("\n", "").split(",")]
        g = __import__("uuid").UUID(schema.UMD_PROVIDER_GUID)
        self.assertEqual(values, [g.fields[0], g.fields[1], g.fields[2]] + list(g.bytes[8:]))
        body = function(UMD, "VOID AdmissionUmdEtwFrameMark(UINT Kind)")
        fields = re.findall(r'TraceLogging(UInt32|UInt64)\([^"]*"(\w+)"\)', body)
        self.assertEqual([(n, "u32" if m == "UInt32" else "u64") for m, n in fields],
                         list(schema.FRAME_MARK))
        self.assertIn('TraceLoggingWrite(AdmissionUmdEtwProvider, "FrameMark"', body)
        self.assertIn("#define ADMISSION_UMD_FRAME_EXECUTE 1u", UMD)
        self.assertEqual(schema.FRAME_KIND_EXECUTE, 1)
        self.assertEqual(schema.FRAME_KIND_PRESENT, 2)

    def test_counters_on_the_real_code(self):
        body = function(UMD, "VOID AdmissionUmdEtwFrameMark(UINT Kind)")
        defines = "\n".join(re.findall(r"#define ADMISSION_UMD_\w+ [^\n]+", UMD))
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "h.c"
            exe = pathlib.Path(tmp) / "h"
            src.write_text(HARNESS.replace("DEFINES", defines).replace("BODY", body))
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                            "-fsanitize=address,undefined", str(src), "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)
        self.assertIn("FRAME_OK", out.stdout)

    def test_registered_at_attach_unregistered_at_detach(self):
        main = function(UMD, "BOOL WINAPI DllMain(")
        self.assertEqual(UMD.count("TraceLoggingRegister("), 1)
        self.assertEqual(UMD.count("TraceLoggingUnregister("), 1)
        attach = main.index("TraceLoggingRegister(")
        self.assertIn("Reason == DLL_PROCESS_ATTACH && !AdmissionUmdEtwRegistered",
                      main[:attach])
        detach = main.index("if (Reason == DLL_PROCESS_DETACH)")
        self.assertGreater(main.index("TraceLoggingUnregister("), detach)

    def test_ddi_marks_every_execution_and_accepted_presents(self):
        self.assertEqual(DDI.count("AdmissionUmdEtwFrameMark(1u);"), 1)
        self.assertEqual(DDI.count("AdmissionUmdEtwFrameMark(2u);"), 1)
        execute = function(DDI, "static VOID APIENTRY ExecuteCommandLists(")
        self.assertRegex(execute, r"AgxD3d12OwnerUnlock\(owner\);\s*AdmissionUmdEtwFrameMark\(1u\);")
        present = function(DDI, "static VOID APIENTRY Present(")
        self.assertIn("if (!reason) AdmissionUmdEtwFrameMark(2u);", present)


if __name__ == "__main__":
    unittest.main()
