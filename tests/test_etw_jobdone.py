"""T3 (gpu-line-etw-provider-plan.md): E1 JobDone from the job worker.

Real bugs these invariants catch:
- an event whose field list drifts from tools/agx_etw_schema.py (the
  decoder would read the wrong column) or that maps a slot member to the
  wrong field name (a swapped field);
- a lost or duplicated JobDone (the K1 acceptance counts one per completed
  fence, dropped and foreign jobs included);
- any work on the disabled path beyond one enable check (no session: no
  lock, no copy, no event);
- an event written with JobTimingLock held, or between a completion and the
  next kick (it must follow the doorbell);
- the timing stamps staying off while a session listens (they used to
  follow Wom1JobDiagnostics only).
"""
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"
BACKEND = (RENDER / "src" / "backend_platform_windows.c").read_text()
ETW = (RENDER / "src" / "etw_windows.c").read_text()
TIMING_H = (RENDER / "include" / "render_job_timing.h").read_text()
sys.path.insert(0, str(ROOT / "tools"))
import agx_etw_schema as schema  # noqa: E402

# schema field -> the C expression the event must carry (the spec)
MEMBER = {
    "Fence": "s->Fence", "ProcessId": "s->ProcessId", "DmaBytes": "s->DmaBytes",
    "DelayCount": "s->DelayCount", "ContextToken": "s->ContextToken",
    "TargetBytes": "s->TargetBytes", "Qpc": "s->Qpc",
    "FwTaStart": "s->FirmwareTaStart", "FwTaEnd": "s->FirmwareTaEnd",
    "FwPstate3dStart": "s->Firmware3dStart", "FwPstate3dEnd": "s->Firmware3dEnd",
    "FirmwareValid": "s->FirmwareValid", "CpuBuild": "s->CpuBuild",
    "CpuComplete": "s->CpuComplete", "Flags": "s->Flags",
    "AheadRefusals": "s->AheadRefusals", "Sub": "s->Sub",
    "FwStamp3dStart": "s->FirmwareStamp3dStart",
    "FwStamp3dEnd": "s->FirmwareStamp3dEnd",
    "FwBlockStart": "s->FirmwareStampBlockStart",
    "FwBlockEnd": "s->FirmwareStampBlockEnd",
    "FirmwareStamps": "s->FirmwareStamps", "IsrQpc": "Job->IsrQpc",
    "DpcQpc": "Job->DpcQpc", "Completion": "Job->Completion",
    "JobInfo": "Job->JobInfo",
    "QpcFrequency": "Job->QpcFrequency",
}


def strip_comments(source):
    return re.sub(r"/\*.*?\*/", " ", source, flags=re.S)


def function(source, name):
    match = re.search(rf"\n(?:static )?(?:VOID|void|int|BOOLEAN|APPLE_AGX_BACKEND_BOOL) {name}\("
                      rf"[^;{{]*?\)\s*\{{", source, re.S)
    assert match, name
    start = match.end() - 1
    depth, index = 1, start + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[match.start():index]


def enum_names(enum):
    block = re.search(rf"typedef enum _{enum} \{{(.*?)\}} {enum};", TIMING_H, re.S).group(1)
    names = re.findall(r"^\s*(\w+)\s*,", strip_comments(block), re.M)
    return [n for n in names if not n.endswith("_COUNT")]


def jobdone_fields():
    body = strip_comments(function(ETW, "AdmissionEtwJobDone"))
    call = body[body.index('TraceLoggingWrite(AdmissionEtwProvider, "JobDone"'):]
    fields = []
    for macro, args in re.findall(r"TraceLogging(UInt32|UInt64|UInt64FixedArray)\(([^()]*)\)", call):
        parts = [a.strip() for a in args.split(",")]
        name = parts[-1].strip('"')
        if macro == "UInt64FixedArray":
            count = {"ADMISSION_JOB_PHASE_COUNT": len(enum_names("ADMISSION_JOB_PHASE")),
                     "ADMISSION_JOB_SUB_COUNT": len(enum_names("ADMISSION_JOB_SUB"))}[parts[1]]
            fields.append((name, ("u64", count), parts[0]))
        else:
            fields.append((name, "u32" if macro == "UInt32" else "u64", parts[0]))
    return fields


def compile_run(source, extra, tmp):
    src = pathlib.Path(tmp) / "harness.c"
    exe = pathlib.Path(tmp) / "harness"
    src.write_text(source)
    build = subprocess.run(
        ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
         "-Wno-unused-function", "-fsanitize=address,undefined",
         "-I", str(RENDER / "include"), str(src), *map(str, extra), "-o", str(exe)],
        capture_output=True, text=True)
    if build.returncode:
        raise AssertionError(build.stdout + build.stderr)
    run = subprocess.run([str(exe)], capture_output=True, text=True)
    return run.returncode, run.stdout + run.stderr


WRITER_HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "render_etw.h"
#define _IRQL_requires_max_(x)
#define PASSIVE_LEVEL 0
static int events;
static void rec(const char *n, unsigned long long v) { printf("F %s %llu\n", n, v); }
static void rec_a(const char *n, const unsigned long long *v, unsigned c) {
  unsigned i; for (i = 0; i < c; ++i) printf("F %s[%u] %llu\n", n, i, v[i]);
}
static int begin(const char *name) { ++events; printf("E %s\n", name); return 0; }
#define TraceLoggingLevel(l) (printf("L %u\n", (unsigned)(l)))
#define TraceLoggingKeyword(k) (printf("K %llu\n", (unsigned long long)(k)))
#define TraceLoggingUInt32(v, n) (rec(n, (unsigned long long)(unsigned)(v)))
#define TraceLoggingUInt64(v, n) (rec(n, (unsigned long long)(v)))
#define TraceLoggingUInt64FixedArray(p, c, n) (rec_a(n, (p), (unsigned)(c)))
#define TraceLoggingWrite(p, name, ...) do { (void)(p); begin(name); __VA_ARGS__; } while (0)
static int AdmissionEtwProvider;
BODY
int main(void) {
  ADMISSION_ETW_JOB job;
  unsigned char *b = (unsigned char *)&job;
  unsigned i;
  for (i = 0; i < sizeof(job); ++i) b[i] = (unsigned char)(i * 7u + 3u);
  AdmissionEtwJobDone(&job);
  AdmissionEtwJobDone(NULL);
  assert(events == 1);
  /* the expected values, read back through the members */
  printf("X Fence %u\n", job.Slot.Fence);
  printf("X ProcessId %u\n", job.Slot.ProcessId);
  printf("X DmaBytes %u\n", job.Slot.DmaBytes);
  printf("X DelayCount %u\n", job.Slot.DelayCount);
  printf("X ContextToken %llu\n", job.Slot.ContextToken);
  printf("X TargetBytes %llu\n", job.Slot.TargetBytes);
  for (i = 0; i < ADMISSION_JOB_PHASE_COUNT; ++i) printf("X Qpc[%u] %llu\n", i, job.Slot.Qpc[i]);
  printf("X FwTaStart %llu\n", job.Slot.FirmwareTaStart);
  printf("X FwTaEnd %llu\n", job.Slot.FirmwareTaEnd);
  printf("X FwPstate3dStart %llu\n", job.Slot.Firmware3dStart);
  printf("X FwPstate3dEnd %llu\n", job.Slot.Firmware3dEnd);
  printf("X FirmwareValid %u\n", job.Slot.FirmwareValid);
  printf("X CpuBuild %u\n", job.Slot.CpuBuild);
  printf("X CpuComplete %u\n", job.Slot.CpuComplete);
  printf("X Flags %u\n", job.Slot.Flags);
  printf("X AheadRefusals %u\n", job.Slot.AheadRefusals);
  for (i = 0; i < ADMISSION_JOB_SUB_COUNT; ++i) printf("X Sub[%u] %llu\n", i, job.Slot.Sub[i]);
  printf("X FwStamp3dStart %llu\n", job.Slot.FirmwareStamp3dStart);
  printf("X FwStamp3dEnd %llu\n", job.Slot.FirmwareStamp3dEnd);
  printf("X FwBlockStart %llu\n", job.Slot.FirmwareStampBlockStart);
  printf("X FwBlockEnd %llu\n", job.Slot.FirmwareStampBlockEnd);
  printf("X FirmwareStamps %u\n", job.Slot.FirmwareStamps);
  printf("X IsrQpc %llu\n", job.IsrQpc);
  printf("X DpcQpc %llu\n", job.DpcQpc);
  printf("X Completion %u\n", job.Completion);
  printf("X JobInfo %u\n", job.JobInfo);
  printf("X QpcFrequency %llu\n", job.QpcFrequency);
  return 0;
}
"""

QUEUE_HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "render_etw.h"
#define VOID void
#define TRUE 1
#define FALSE 0
typedef unsigned int ULONG;
typedef unsigned long long ULONGLONG;
typedef unsigned char BOOLEAN, KIRQL;
typedef int KSPIN_LOCK;
typedef struct {
  BOOLEAN JobStamps;
  KSPIN_LOCK JobTimingLock;
  ADMISSION_JOB_TIMING_STATE JobTiming;
  ADMISSION_JOB_IRQ_STAMPS JobIrqStamps;
  ADMISSION_ETW_QUEUE EtwQueue;
} ADMISSION_PLATFORM_RUNTIME;
static int depth, locks, enabled, enable_checks, events;
static unsigned seen_fence[64], seen_completion[64];
static unsigned long long seen_isr[64], seen_kick[64];
static unsigned seen_info[64];
static void KeAcquireSpinLock(KSPIN_LOCK *l, KIRQL *o) { (void)l; *o = 0; assert(depth == 0); ++depth; ++locks; }
static void KeReleaseSpinLock(KSPIN_LOCK *l, KIRQL o) { (void)l; (void)o; assert(depth == 1); --depth; }
#define RtlCopyMemory memcpy
int AdmissionEtwJobTimingEnabled(void) { ++enable_checks; return enabled; }
void AdmissionEtwJobDone(const ADMISSION_ETW_JOB *job) {
  assert(depth == 0); /* never with JobTimingLock held */
  assert(job->QpcFrequency == 24000000ULL);
  seen_fence[events] = job->Slot.Fence;
  seen_completion[events] = job->Completion;
  seen_isr[events] = job->IsrQpc;
  seen_kick[events] = job->Slot.Qpc[AdmissionJobPhaseBackendAfter];
  seen_info[events] = job->JobInfo;
  ++events;
}
BODY
static ADMISSION_PLATFORM_RUNTIME r;
static void job(unsigned fence, unsigned pid) {
  assert(AdmissionJobTimingBegin(&r.JobTiming, fence, pid, 0x1000u + pid, 64u, 100u * fence));
  assert(AdmissionJobTimingMark(&r.JobTiming, fence, AdmissionJobPhaseBackendAfter, 100u * fence + 10u));
  assert(AdmissionJobTimingMark(&r.JobTiming, fence, AdmissionJobPhaseComplete, 100u * fence + 90u));
  assert(AdmissionJobIrqStampComplete(&r.JobIrqStamps, fence, 100u * fence + 10u,
                                      100u * fence + 90u, 100u * fence + 80u, 100u * fence + 85u,
                                      pid == 4u ? 0u : ADMISSION_JOB_INFO_UMD_BATCH));
}
int main(void) {
  unsigned i;
  AdmissionJobTimingInitialize(&r.JobTiming, 24000000ULL);
  /* no diagnostics, no session: no enable check, no lock, no event */
  r.JobStamps = FALSE; enabled = 1;
  job(1u, 7u);
  AdmissionEtwJobQueueWindows(&r, 1u, 0u);
  AdmissionEtwJobFlushWindows(&r);
  assert(enable_checks == 0 && locks == 0 && events == 0);
  /* stamps on (diagnostics), no session: one check each, nothing else */
  r.JobStamps = TRUE; enabled = 0;
  for (i = 2u; i < 7u; ++i) { job(i, 7u); AdmissionEtwJobQueueWindows(&r, i, 0u); }
  AdmissionEtwJobFlushWindows(&r);
  assert(enable_checks == 5 && locks == 0 && events == 0);
  /* a session: every completed fence once, in order, foreign and dropped */
  enabled = 1;
  job(10u, 7u); AdmissionEtwJobQueueWindows(&r, 10u, 0u);
  job(11u, 4u); AdmissionEtwJobQueueWindows(&r, 11u, 0u);    /* DWM */
  job(12u, 7u); AdmissionEtwJobQueueWindows(&r, 12u, 1u);    /* dropped */
  assert(events == 0); /* nothing on the completion side */
  AdmissionEtwJobFlushWindows(&r);
  assert(depth == 0 && events == 3);
  assert(seen_fence[0] == 10u && seen_fence[1] == 11u && seen_fence[2] == 12u);
  assert(seen_completion[2] == 1u && seen_completion[0] == 0u);
  assert(seen_isr[1] == 1180u && seen_kick[1] == 1110u);
  assert(seen_info[0] == ADMISSION_JOB_INFO_UMD_BATCH && seen_info[1] == 0u);
  AdmissionEtwJobFlushWindows(&r);
  assert(events == 3);
  /* a fence whose slot the ring reused: counted, not written */
  AdmissionEtwJobQueueWindows(&r, 999u, 0u);
  AdmissionEtwJobFlushWindows(&r);
  assert(events == 3 && r.EtwQueue.Dropped == 1u);
  /* a full queue drops the oldest and counts it */
  for (i = 0; i < ADMISSION_ETW_PENDING + 4u; ++i) {
    job(20u + i, 7u);
    AdmissionEtwJobQueueWindows(&r, 20u + i, 0u);
  }
  assert(r.EtwQueue.Dropped == 5u && r.EtwQueue.Count == ADMISSION_ETW_PENDING);
  AdmissionEtwJobFlushWindows(&r);
  assert(events == 3 + (int)ADMISSION_ETW_PENDING);
  assert(seen_fence[3] == 24u && seen_fence[events - 1] == 20u + ADMISSION_ETW_PENDING + 3u);
  assert(r.EtwQueue.Written == 3u + ADMISSION_ETW_PENDING);
  printf("QUEUE_OK\n");
  return 0;
}
"""


class JobDoneTests(unittest.TestCase):
    def test_field_list_is_the_schema(self):
        fields = jobdone_fields()
        self.assertEqual([(n, k) for n, k, _ in fields], list(schema.JOB_DONE))
        self.assertEqual(enum_names("ADMISSION_JOB_PHASE"),
                         ["AdmissionJobPhase" + p for p in schema.PHASES])
        self.assertEqual(enum_names("ADMISSION_JOB_SUB"),
                         ["AdmissionJobSub" + p for p in schema.SUBS])
        for name, _, expr in fields:
            self.assertEqual(expr, MEMBER[name], name)
        body = strip_comments(function(ETW, "AdmissionEtwJobDone"))
        self.assertIn("TraceLoggingLevel(ADMISSION_ETW_LEVEL)", body)
        self.assertIn("TraceLoggingKeyword(ADMISSION_ETW_KEYWORD_JOB_TIMING)", body)
        self.assertEqual(body.count("TraceLoggingWrite("), 1)

    def test_writer_carries_each_member_under_its_name(self):
        body = function(ETW, "AdmissionEtwJobDone")
        with tempfile.TemporaryDirectory() as tmp:
            code, out = compile_run(WRITER_HARNESS.replace("BODY", body), [], tmp)
        self.assertEqual(code, 0, out)
        got = dict(re.findall(r"^F (\S+) (\d+)$", out, re.M))
        want = dict(re.findall(r"^X (\S+) (\d+)$", out, re.M))
        self.assertEqual(list(got), schema.flat_columns(schema.JOB_DONE))
        self.assertEqual(got, want)
        self.assertIn("L 5", out)
        self.assertIn("K 1", out)

    def test_queue_and_flush_on_the_real_code(self):
        body = (function(BACKEND, "AdmissionEtwJobQueueWindows") +
                function(BACKEND, "AdmissionEtwJobFlushWindows"))
        with tempfile.TemporaryDirectory() as tmp:
            code, out = compile_run(
                QUEUE_HARNESS.replace("BODY", body),
                [RENDER / "src" / "render_job_timing.c",
                 RENDER / "src" / "render_etw_queue.c"], tmp)
        self.assertEqual(code, 0, out)
        self.assertIn("QUEUE_OK", out)

    def test_written_after_the_doorbell_never_on_the_completion_side(self):
        complete = function(BACKEND, "AdmissionBackendComplete")
        self.assertNotIn("AdmissionEtwJobFlushWindows", complete)
        self.assertRegex(
            complete,
            r"InterlockedExchange\(&adapter->SubmitReportedFence, \(LONG\)Fence\);\s*"
            r"#if defined\(APPLE_AGX_GPUVA_G3_QUALIFICATION\)\s*"
            r"AdmissionEtwJobQueueWindows\(runtime, Fence, \(ULONG\)Status\);")
        kick = function(BACKEND, "AdmissionJobWindowKickWindows")
        self.assertRegex(
            kick, r"AdmissionJobTimingMarkWindows\(runtime, next, AdmissionJobPhaseBackendAfter\);\s*"
                  r"AdmissionEtwJobFlushWindows\(runtime\);")
        worker = function(BACKEND, "AdmissionPlatformWorker")
        self.assertRegex(
            worker, r"AdmissionJobPhaseBackendAfter\);\s*AdmissionEtwJobFlushWindows\(runtime\);")
        self.assertRegex(
            worker, r"AdmissionEtwJobFlushWindows\(runtime\);\s*#endif\s*"
                    r"AdmissionPlatformWorkerFinished\(runtime\);\s*\}$")
        self.assertEqual(BACKEND.count("AdmissionEtwJobFlushWindows(runtime);"), 3)
        self.assertEqual(BACKEND.count("AdmissionEtwJobQueueWindows(runtime"), 1)

    def test_timing_stamps_follow_the_session_too(self):
        self.assertIn("#define ADMISSION_JOB_STAMPS_ON(r) ((r)->JobDiagnostics || (r)->JobStamps)",
                      BACKEND)
        for name in ("AdmissionJobTimingMarkWindows", "AdmissionJobTimingSubAtWindows",
                     "AdmissionJobTimingSubWindows", "AdmissionJobTimingDelayWindows",
                     "AdmissionJobTimingTargetWindows", "AdmissionJobTimingCpuWindows",
                     "AdmissionJobTimingNoteWindows", "AdmissionJobAheadNoteRefusalWindows",
                     "AdmissionJobTimingPstateWindows", "AdmissionJobTimingFirmwareWindows"):
            text = function(BACKEND, name)
            self.assertIn("ADMISSION_JOB_STAMPS_ON(runtime)", text, name)
            self.assertNotIn("runtime->JobDiagnostics", text, name)


if __name__ == "__main__":
    unittest.main()
