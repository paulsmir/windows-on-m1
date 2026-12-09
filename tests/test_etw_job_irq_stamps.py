"""T2 (gpu-line-etw-provider-plan.md): mailbox ISR/DPC stamps of each job.

Real bugs these invariants catch:
- a stale stamp: the previous job's interrupt (or one the poll beat) shown
  as this job's ISR/DPC time, which would put a negative or inflated
  "detect" split into every frame budget;
- a retried completion overwriting the stamps it already recorded with the
  next job's interrupt (or with zero);
- a lock or an ETW call added at DIRQL in the mailbox ISR/DPC;
- the Wom1JobTiming971 receipt growing or moving (its decoder refuses a
  size it does not know).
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
sys.path.insert(0, str(ROOT / "tools"))
import agx_gpu_frame_breakdown as breakdown  # noqa: E402

HARNESS = r"""
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "render_job_timing.h"

int main(void) {
  static ADMISSION_JOB_IRQ_STAMPS s;
  const ADMISSION_JOB_IRQ_STAMP *r;
  /* interrupt inside the job: both kept */
  assert(AdmissionJobIrqStampComplete(&s, 10u, 100u, 200u, 150u, 160u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 10u);
  assert(r && r->IsrQpc == 150u && r->DpcQpc == 160u && r->Info == 0x3u);
  /* the job info is kept when the stamps are not */
  assert(AdmissionJobIrqStampComplete(&s, 17u, 0u, 0u, 5u, 6u, 0x2u));
  r = AdmissionJobIrqStampFind(&s, 17u);
  assert(r && r->Info == 0x2u && r->IsrQpc == 0u);
  /* polled completion: no interrupt since the last take */
  assert(AdmissionJobIrqStampComplete(&s, 11u, 300u, 400u, 0u, 0u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 11u);
  assert(r && r->IsrQpc == 0u && r->DpcQpc == 0u);
  /* the previous job's interrupt, before this job's kick: dropped */
  assert(AdmissionJobIrqStampComplete(&s, 12u, 500u, 600u, 450u, 460u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 12u);
  assert(r && r->IsrQpc == 0u && r->DpcQpc == 0u);
  /* an interrupt after the completion was observed: dropped */
  assert(AdmissionJobIrqStampComplete(&s, 13u, 700u, 800u, 801u, 802u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 13u);
  assert(r && r->IsrQpc == 0u && r->DpcQpc == 0u);
  /* a DPC older than the ISR (the previous interrupt's): ISR only */
  assert(AdmissionJobIrqStampComplete(&s, 14u, 900u, 1000u, 950u, 940u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 14u);
  assert(r && r->IsrQpc == 950u && r->DpcQpc == 0u);
  /* a DPC after the completion was seen: ISR only */
  assert(AdmissionJobIrqStampComplete(&s, 15u, 1100u, 1200u, 1150u, 1250u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 15u);
  assert(r && r->IsrQpc == 1150u && r->DpcQpc == 0u);
  /* no kick stamp: nothing to bound the interrupt by */
  assert(AdmissionJobIrqStampComplete(&s, 16u, 0u, 1400u, 1350u, 1360u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 16u);
  assert(r && r->IsrQpc == 0u && r->DpcQpc == 0u);
  /* a retried completion keeps the first record */
  assert(!AdmissionJobIrqStampComplete(&s, 10u, 100u, 200u, 0u, 0u, 0x3u));
  r = AdmissionJobIrqStampFind(&s, 10u);
  assert(r && r->IsrQpc == 150u && r->DpcQpc == 160u);
  /* the ring reuses the slot: the old fence is gone, never stale */
  assert(AdmissionJobIrqStampComplete(&s, 10u + ADMISSION_JOB_TIMING_CAPACITY,
                                      2000u, 2100u, 2050u, 2060u, 0x3u));
  assert(AdmissionJobIrqStampFind(&s, 10u) == NULL);
  r = AdmissionJobIrqStampFind(&s, 10u + ADMISSION_JOB_TIMING_CAPACITY);
  assert(r && r->IsrQpc == 2050u);
  assert(AdmissionJobIrqStampFind(&s, 99u) == NULL);
  assert(!AdmissionJobIrqStampComplete(&s, 0u, 1u, 2u, 1u, 2u, 0x3u));
  printf("STATE %zu\n", sizeof(ADMISSION_JOB_TIMING_STATE));
  return 0;
}
"""


def body(source, name):
    match = re.search(rf"\b{name}\s*\([^;{{]*?\)\s*\{{", source, re.S)
    assert match, name
    depth, index = 1, match.end()
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[match.end():index - 1]


class JobIrqStampTests(unittest.TestCase):
    def test_stamp_rules_on_the_real_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = pathlib.Path(tmp) / "harness.c"
            exe = pathlib.Path(tmp) / "harness"
            src.write_text(HARNESS)
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                 "-fsanitize=address,undefined", "-I", str(RENDER / "include"),
                 str(src), str(RENDER / "src" / "render_job_timing.c"),
                 "-o", str(exe)], check=True)
            out = subprocess.run([str(exe)], check=True, capture_output=True,
                                 text=True).stdout
        # the 971 receipt (the whole timing state) keeps its v5 size
        state = int(re.search(r"STATE (\d+)", out).group(1))
        self.assertEqual(state, breakdown.KMD_HEADER.size +
                         breakdown.KMD_SLOTS * breakdown.KMD_SLOT_V5.size)

    def test_isr_and_dpc_store_one_qpc_without_a_lock(self):
        isr = body(BACKEND, "AdmissionPlatformMailboxInterrupt")
        dpc = body(BACKEND, "AdmissionPlatformMailboxDpc")
        self.assertRegex(isr, r"if \(moved != 0u && runtime->JobStamps\)\s*"
                              r"runtime->IrqLastIsrQpc = \(LONG64\)AdmissionJobQpc\(\);")
        self.assertRegex(dpc, r"if \(runtime->JobStamps\)\s*"
                              r"runtime->IrqLastDpcQpc = \(LONG64\)AdmissionJobQpc\(\);")
        for text in (isr, dpc):
            self.assertNotIn("SpinLock", text)
            self.assertNotIn("JobTiming", text.replace("JobStamps", ""))
        self.assertEqual(BACKEND.count("IrqLastIsrQpc ="), 1)
        self.assertEqual(BACKEND.count("IrqLastDpcQpc ="), 1)

    def test_worker_takes_and_clears_after_the_retry_check(self):
        helper = body(BACKEND, "AdmissionJobIrqStampWindows")
        find = helper.index("AdmissionJobIrqStampFind(")
        take_isr = helper.index("InterlockedExchange64(&runtime->IrqLastIsrQpc, 0)")
        take_dpc = helper.index("InterlockedExchange64(&runtime->IrqLastDpcQpc, 0)")
        self.assertLess(find, take_isr)
        self.assertLess(find, take_dpc)
        self.assertIn("!runtime->JobStamps", helper[:find])
        self.assertIn("slot->Qpc[AdmissionJobPhaseBackendAfter]", helper)
        # T5: kind and UMD batch from the completing job image
        self.assertIn("job = &runtime->Backend.PendingJob;", helper)
        self.assertRegex(helper, r"info = \(job->Kind == AppleAgxBackendJobCompute \? "
                                 r"ADMISSION_JOB_INFO_COMPUTE : 0u\) \|\s*"
                                 r"\(job->CommandVa != 0ULL \? ADMISSION_JOB_INFO_UMD_BATCH : 0u\);")
        self.assertRegex(helper, r"complete, isr, dpc, info\);")
        self.assertIn("slot->Qpc[AdmissionJobPhaseComplete]", helper)
        # every use outside the declaration is a store (ISR/DPC) or a take
        code = re.sub(r"/\*.*?\*/", " ", BACKEND, flags=re.S)
        code = code.replace("volatile LONG64 IrqLastIsrQpc, IrqLastDpcQpc;", "")
        uses = re.findall(r"(&?)runtime->IrqLast(?:Isr|Dpc)Qpc(\s*=)?", code)
        self.assertEqual(len(uses), 4)
        self.assertTrue(all(amp or eq for amp, eq in uses), uses)

    def test_recorded_right_after_the_completion_stamp(self):
        self.assertRegex(
            BACKEND,
            r"AdmissionJobTimingMarkWindows\(runtime, Fence, AdmissionJobPhaseComplete\);\s*"
            r"AdmissionJobIrqStampWindows\(runtime, Fence\);")

    def test_job_stamps_follow_diagnostics_or_the_trace_keyword(self):
        start = body(BACKEND, "AdmissionJobTimingStartWindows")
        self.assertRegex(start, r"runtime->JobStamps =\s*runtime->JobDiagnostics \|\| "
                                r"AdmissionEtwJobTimingEnabled\(\) \? TRUE : FALSE;")
        self.assertLess(start.index("runtime->JobStamps ="),
                        start.index("AdmissionJobTimingBegin("))


if __name__ == "__main__":
    unittest.main()
