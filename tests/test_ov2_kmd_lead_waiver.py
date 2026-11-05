"""OV2 (KMD): an independent compute successor's lead Barrier is satisfied
on arrival (render_job_window.h ADMISSION_JOB_WINDOW_OV2_*).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- A waiver for anything but a kicked COMPUTE_ON_3D pair whose successor the
  parser flagged (VdmBarrier NONE) and whose running job is a render of the
  same WDDM context and process: a compute job would overlap a render it
  depends on.
- Any byte of the lead Barrier that changes with the switch off (golden
  hash of the sidecar captured with the base f209869c8 builder glue), or a
  waived Barrier that differs in anything but its WaitValue (queue, slot,
  stamp address, self stamp stay; no provider/runtime validation changes).
- The device feature reported, or NONE admitted by the parser, without both
  Wom1Ov2NoHazardLead = 1 and Q2c (Wom1ComputeOwnQueue).
- A successor that ends before the render head completing out of fence
  order (DMA_COMPLETED order: the head first, then the batched promotion).
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from test_render_job_depth2_caps_rc98 import SHARED, SHARED_SOURCES, WORKER, RENDER

ROOT = Path(__file__).resolve().parents[1]
LIFECYCLE = RENDER / 'src/lifecycle.c'
GPUVA = RENDER / 'src/gpuva_g3_windows.c'

# FNV-1a of the compute sidecar (object 39) after the switch-off Barrier;
# captured with AdmissionBuildLeadBarrier of f209869c8 (before OV2).
GOLDEN_SIDECAR = '259da6ab395c4457'
GOLDEN_SIDECAR_ON_COMPUTE = '15c08711fe8f4f67'


def cc(source, extra, name='t'):
    with tempfile.TemporaryDirectory(prefix='ov2-kmd-') as d:
        p = Path(d)
        (p / (name + '.c')).write_text(source)
        build = subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                                '-fsanitize=address,undefined', '-ftrivial-auto-var-init=pattern',
                                '-I', str(SHARED / 'include'), '-I', str(RENDER / 'include'),
                                str(p / (name + '.c')), *extra, '-o', str(p / name)],
                               capture_output=True, text=True)
        if build.returncode:
            return build.returncode, build.stdout + build.stderr
        run = subprocess.run([str(p / name)], capture_output=True, text=True, timeout=60)
        return run.returncode, run.stdout + run.stderr


TRUTH = r'''
#include <assert.h>
#include <stdio.h>
#include "render_job_window.h"
static ADMISSION_JOB_WINDOW_JOB job(unsigned kind, unsigned long long ctx, unsigned independent) {
  ADMISSION_JOB_WINDOW_JOB j = {0};
  j.Fence = kind; j.Kind = kind; j.Process = 0x77; j.Context = ctx; j.Independent = independent;
  return j;
}
int main(void) {
  const unsigned on3d = ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_3D;
  ADMISSION_JOB_WINDOW_JOB r = job(ADMISSION_JOB_WINDOW_KIND_RENDER, 0x1000, 0);
  ADMISSION_JOB_WINDOW_JOB rp = job(ADMISSION_JOB_WINDOW_KIND_RENDER_PRELUDE, 0x1000, 0);
  ADMISSION_JOB_WINDOW_JOB c = job(ADMISSION_JOB_WINDOW_KIND_COMPUTE, 0x1000, 1);
  ADMISSION_JOB_WINDOW_JOB plain = job(ADMISSION_JOB_WINDOW_KIND_COMPUTE, 0x1000, 0);
  ADMISSION_JOB_WINDOW_JOB other = c, proc = c, none = c;
  ADMISSION_JOB_WINDOW_JOB present = job(ADMISSION_JOB_WINDOW_KIND_PRESENT, 0x1000, 1);
  ADMISSION_JOB_WINDOW_JOB comp = job(ADMISSION_JOB_WINDOW_KIND_COMPUTE, 0x1000, 0);
  ADMISSION_JOB_WINDOW_OV2_RECEIPT receipt;
  unsigned i, due = 0;
  other.Context = 0x2000; proc.Process = 0x78; none.Context = 0;
  /* the one waived shape: render (with or without prelude) -> flagged compute */
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &c) == ADMISSION_JOB_WINDOW_OV2_WAIVE);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &rp, &c) == ADMISSION_JOB_WINDOW_OV2_WAIVE);
  assert(AdmissionJobWindowOv2Refusal(0, on3d, &r, &c) == ADMISSION_JOB_WINDOW_OV2_OFF);
  for (i = 0; i <= 4u; ++i)
    if (i != on3d) assert(AdmissionJobWindowOv2Refusal(1, i, &r, &c) == ADMISSION_JOB_WINDOW_OV2_CLASS);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &plain) == ADMISSION_JOB_WINDOW_OV2_NOT_FLAGGED);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &present) == ADMISSION_JOB_WINDOW_OV2_NOT_FLAGGED);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, 0) == ADMISSION_JOB_WINDOW_OV2_NOT_FLAGGED);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &comp, &c) == ADMISSION_JOB_WINDOW_OV2_RUNNING_KIND);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &other) == ADMISSION_JOB_WINDOW_OV2_CONTEXT);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &proc) == ADMISSION_JOB_WINDOW_OV2_CONTEXT);
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &none) == ADMISSION_JOB_WINDOW_OV2_CONTEXT);
  r.Context = 0; none.Context = 0;
  assert(AdmissionJobWindowOv2Refusal(1, on3d, &r, &none) == ADMISSION_JOB_WINDOW_OV2_CONTEXT);
  /* wait value: only a waived COMPUTE_ON_3D Barrier takes the read stamp */
  assert(AdmissionJobWindowOv2WaitValue(on3d, 0x3d00, 0) == 0x3d00);
  assert(AdmissionJobWindowOv2WaitValue(on3d, 0x3d00, 0x3c00) == 0x3c00);
  assert(AdmissionJobWindowOv2WaitValue(ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_COMPUTE, 0x2100, 0x3c00) == 0x2100);
  assert(AdmissionJobWindowOv2WaitValue(ADMISSION_JOB_WINDOW_BARRIER_TA_ON_3D, 0x3d00, 0x3c00) == 0x3d00);
  /* receipt: counts, reasons, export cadence */
  AdmissionJobWindowOv2ReceiptInitialize(&receipt);
  assert(receipt.Version == ADMISSION_JOB_WINDOW_OV2_RECEIPT_VERSION && receipt.Bytes == sizeof(receipt));
  assert(AdmissionJobWindowOv2Note(&receipt, 0, 9, 0x3d00, 0x3c00) == 1u);
  assert(receipt.Waived == 1 && receipt.LastFence == 9 && receipt.LastExpected == 0x3d00 &&
         receipt.LastWaitValue == 0x3c00);
  assert(AdmissionJobWindowOv2Note(&receipt, ADMISSION_JOB_WINDOW_OV2_STAMP, 10, 1, 1) == 1u);
  assert(AdmissionJobWindowOv2Note(&receipt, 99u, 11, 1, 1) == 1u);
  assert(receipt.Refused[ADMISSION_JOB_WINDOW_OV2_STAMP] == 1 && receipt.Considered == 3 &&
         receipt.LastFence == 9);
  for (i = 3; i < 512; ++i) due += AdmissionJobWindowOv2Note(&receipt, 2, i, 0, 0);
  assert(receipt.Considered == 512 && due == 13u + 2u); /* 4..16, 256, 512 */
  puts("OV2_TRUTH_OK");
  return 0;
}
'''

LEAD = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "apple_agx_render_shared_memory.h"
#include "apple_agx_g13_queue_provider.h"
#include "render_job_window.h"
#define RtlZeroMemory(p,n) memset(p,0,n)
typedef unsigned long ULONG;
typedef struct {
 struct {APPLE_AGX_RENDER_SHARED_MEMORY_OWNER RenderSharedMemory;} Initdata;
 struct {APPLE_AGX_BACKEND_JOB_IMAGE PendingJob; APPLE_AGX_BACKEND_RUNTIME_PHASE Phase;} Backend;
 ULONG Depth2KickBarrier; ULONG Depth2WaiveStamp; unsigned RcReceiptEnabled;
 struct {unsigned CFence,WaitLow,WaitHigh,WaitValue;} RcCurrent;
} ADMISSION_PLATFORM_RUNTIME;
@@FUNCTIONS@@
static APPLE_AGX_RENDER_SHARED_MEMORY_OWNER owner;
static unsigned char objects[40][0x10000];
static unsigned read32(const void *p) { unsigned v; memcpy(&v,p,4); return v; }
static unsigned long long fnv(const unsigned char *p, unsigned n) {
  unsigned long long h=1469598103934665603ULL; unsigned i;
  for(i=0;i<n;++i) { h^=p[i]; h*=1099511628211ULL; }
  return h;
}
static void setup(void) {
  unsigned n;
  memset(&owner,0,sizeof(owner)); memset(objects,0,sizeof(objects));
  owner.ObjectCount=40;owner.Initialized=owner.Built=owner.NotifierFlight=1;
  for(n=0;n<40;++n) {
    owner.Objects[n].CpuAddress=objects[n];owner.Objects[n].Length=sizeof(objects[n]);
    owner.Objects[n].State=AppleAgxMemoryGpuMapped;
    owner.VirtualAddresses[n]=0xffffffa000000000ULL+(unsigned long long)n*0x10000;
    owner.Objects[n].GpuVirtualAddress=owner.VirtualAddresses[n];
  }
}
/* builds N+1's lead Barrier (set 1, self stamp 0x182a) behind running job
 * kind; returns the sidecar hash and the Barrier words */
static unsigned long long lead(ULONG cls, unsigned waive, unsigned w[4], unsigned long long *addr) {
  static ADMISSION_PLATFORM_RUNTIME rt;
  APPLE_AGX_BACKEND_JOB_IMAGE next;
  const unsigned char *b;
  setup();
  assert(AppleAgxRenderFlightBegin(&owner,0x182au));
  memset(&rt,0,sizeof(rt)); memset(&next,0,sizeof(next));
  rt.Initdata.RenderSharedMemory=owner;
  rt.Backend.Phase=AppleAgxBackendRuntimeSubmitted;
  rt.Backend.PendingJob.Kind=cls==ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_COMPUTE ?
      AppleAgxBackendJobCompute : AppleAgxBackendJobRender;
  rt.Backend.PendingJob.D3ExpectedStamp=0x3d0a5d00u; rt.Backend.PendingJob.D3Event=1u;
  rt.Backend.PendingJob.ComputeExpectedStamp=0x1829u; rt.Backend.PendingJob.ComputeEvent=2u;
  rt.Depth2KickBarrier=cls; rt.Depth2WaiveStamp=waive;
  assert(AdmissionBuildLeadBarrier(&rt,ADMISSION_JOB_WINDOW_QUEUE_COMPUTE,1u,0x182au,&next));
  owner=rt.Initdata.RenderSharedMemory;
  b=objects[39]+0xa824;
  *addr=(unsigned long long)read32(b)|((unsigned long long)read32(b+4)<<32);
  w[0]=read32(objects[39]+0xa82c); w[1]=read32(objects[39]+0xa830); w[2]=read32(objects[39]+0xa834);
  w[3]=next.LeadBarrierAddress!=0;
  return fnv(objects[39],sizeof(objects[39]));
}
int main(void) {
  unsigned off[4], on[4], cmp[4], cmpw[4];
  unsigned long long a0, a1, a2, a3;
  const unsigned long long h0=lead(ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_3D,0u,off,&a0);
  const unsigned long long hc=lead(ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_COMPUTE,0u,cmp,&a2);
  printf("GOLDEN %016llx %016llx\n",h0,hc);
  assert(off[0]==0x3d0a5d00u && off[1]==1u && off[2]==0x182au && off[3]);
  assert(a0==AppleAgxRenderSharedMemoryFirmwareStampAddress(&owner,APPLE_AGX_RENDER_STAMP_QUEUE_3D));
#ifdef OV2_WAIVER
  {
    const unsigned long long h1=lead(ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_3D,0x3d0a5c00u,on,&a1);
    /* only the WaitValue differs: same stamp address, slot, self stamp */
    assert(on[0]==0x3d0a5c00u && on[1]==off[1] && on[2]==off[2] && on[3] && a1==a0);
    memcpy(objects[39]+0xa82c,&off[0],4);
    assert(fnv(objects[39],sizeof(objects[39]))==h0 && h1!=h0);
    /* a waive stamp never changes another class's Barrier */
    assert(lead(ADMISSION_JOB_WINDOW_BARRIER_COMPUTE_ON_COMPUTE,0x3d0a5c00u,cmpw,&a3)==hc &&
           cmpw[0]==0x1829u && a3==a2);
  }
#else
  (void)on; (void)a1; (void)cmpw; (void)a3;
#endif
  puts("OV2_LEAD_OK");
  return 0;
}
'''

COMPLETION = r'''
@@RUNTIME@@
#undef assert
#define assert(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); ++QueueRuntimeFailures; } } while (0)
/* OV2: the compute successor ends while the render head still runs (its
 * lead Barrier was satisfied on arrival). Nothing completes until the head
 * does; then the head is reported, and the successor at once after it. */
static void successor_first(int event_before_head) {
  TEST_FIXTURE f; APPLE_AGX_G13_QUEUE_RUNTIME_SUBMISSION p,s;
  APPLE_AGX_G13_QUEUE_RUNTIME_COMPLETION c;
  unsigned char event[APPLE_AGX_G13_EVENT_MESSAGE_SIZE];
  TestInitialize(&f);TestEnableCompute(&f);
  f.Runtime.TaFirstRun=f.Runtime.D3FirstRun=f.Runtime.ComputeFirstRun=0;
  f.Runtime.BufferManagerInitialized=1;
  f.TaWrite=f.TaDone=0x40;f.D3Write=f.D3Done=0x20;f.ComputeWrite=f.ComputeDone=0x10;
  f.TaStamp=0x100;f.D3Stamp=0x200;f.ComputeStamp=0x300;
  p=TestSubmission(&f,0x50u);p.Ta.GpuAddressCount=1u; /* manager initialized: no InitBM */
  assert(AppleAgxG13QueueRuntimeSubmit(&f.Runtime,&p)==AppleAgxG13QueueRuntimeResultOk);
  memset(&s,0,sizeof(s));
  s.Fence=0x51u;s.Successor=1;s.ComputeOnly=1;s.NowTicks=1000ULL;
  s.Compute.Source=f.ComputeSource;s.Compute.Destination=f.ComputeDestination;
  s.Compute.Bytes=sizeof(f.ComputeSource);
  s.Compute.GpuAddresses[0]=0x1500400000ULL;s.Compute.GpuAddresses[1]=0x1500300000ULL;
  s.Compute.GpuAddressCount=2u;s.Compute.ExpectedStamp=0x301u;
  assert(AppleAgxG13QueueRuntimeSubmitCompute(&f.Runtime,&s)==AppleAgxG13QueueRuntimeResultOk);
  assert(f.Runtime.PendingFence==0x50u && f.Runtime.Successor.Fence==0x51u &&
         f.Runtime.Successor.ComputeTerminal);
  /* the successor ends first (its own stamp and done pointer) */
  f.ComputeStamp=s.Compute.ExpectedStamp;f.ComputeDone=f.ComputeWrite;
  TestEvent(event,11u,APPLE_AGX_G13_EVENT_COUNT);
  assert(AppleAgxG13QueueRuntimeHandleEvent(&f.Runtime,event,sizeof(event))==AppleAgxG13QueueRuntimeResultOk);
  assert(!AppleAgxG13QueueRuntimeTakeCompletion(&f.Runtime,&c));
  assert(f.Runtime.Successor.ComputePending.Complete && f.Runtime.PendingFence==0x50u);
  if(event_before_head) {
    /* a TA-only event: the head is still not complete */
    f.TaStamp=p.Ta.ExpectedStamp;f.TaDone=f.TaWrite;
    TestEvent(event,7u,APPLE_AGX_G13_EVENT_COUNT);
    assert(AppleAgxG13QueueRuntimeHandleEvent(&f.Runtime,event,sizeof(event))==AppleAgxG13QueueRuntimeResultOk);
    assert(!AppleAgxG13QueueRuntimeTakeCompletion(&f.Runtime,&c));
  }
  /* the head ends: reported first, then the batched promotion */
  f.TaStamp=p.Ta.ExpectedStamp;f.TaDone=f.TaWrite;
  f.D3Stamp=p.D3.ExpectedStamp;f.D3Done=f.D3Write;
  TestEvent(event,7u,9u);
  assert(AppleAgxG13QueueRuntimeHandleEvent(&f.Runtime,event,sizeof(event))==AppleAgxG13QueueRuntimeResultOk);
  assert(AppleAgxG13QueueRuntimeTakeCompletion(&f.Runtime,&c) && c.Fence==0x50u &&
         c.Status==AppleAgxG13QueueCompletionSuccess);
  assert(f.Runtime.BatchedPromotions==1u && f.Runtime.PendingFence==0x51u);
  assert(AppleAgxG13QueueRuntimeTakeCompletion(&f.Runtime,&c) && c.Fence==0x51u &&
         c.Status==AppleAgxG13QueueCompletionSuccess);
  assert(!AppleAgxG13QueueRuntimeTakeCompletion(&f.Runtime,&c));
  assert(f.Runtime.Phase==AppleAgxG13QueueRuntimeReady);
}
int main(void) {
  successor_first(0); successor_first(1);
  if (QueueRuntimeFailures) { printf("failures %u\n", QueueRuntimeFailures); return 1; }
  puts("OV2_COMPLETION_OK");
  return 0;
}
'''


def lead_functions(text):
    return re.search(r'^static APPLE_AGX_BACKEND_BOOL AdmissionBuildLeadBarrier\(.*?^}', text, re.M | re.S)[0]


class Ov2KmdLeadWaiver(unittest.TestCase):
    def test_waiver_truth_table_and_receipt(self):
        code, out = cc(TRUTH, [str(RENDER / 'src/render_job_window.c')])
        self.assertEqual(code, 0, out)
        self.assertIn('OV2_TRUTH_OK', out)

    def run_lead(self, worker_text, waiver):
        source = LEAD.replace('@@FUNCTIONS@@', lead_functions(worker_text))
        if waiver:
            source = '#define OV2_WAIVER 1\n' + source
        else:
            # the base glue has no waiver input
            source = source.replace('ULONG Depth2WaiveStamp; ', 'ULONG Depth2WaiveStamp; ')
        code, out = cc(source, [str(SHARED / 'src' / n) for n in SHARED_SOURCES] +
                       [str(RENDER / 'src/render_job_window.c')])
        self.assertEqual(code, 0, out)
        self.assertIn('OV2_LEAD_OK', out)
        return re.search(r'GOLDEN (\w+) (\w+)', out).groups()

    def test_lead_barrier_golden_off_and_waived_wait_value(self):
        golden = self.run_lead(WORKER.read_text(), True)
        self.assertEqual(golden, (GOLDEN_SIDECAR, GOLDEN_SIDECAR_ON_COMPUTE))

    def test_feature_only_with_switch_and_q2c(self):
        worker = WORKER.read_text()
        gate = re.search(r'runtime->Ov2NoHazardLead =\s*.*?;', worker, re.S)[0]
        publish = re.search(r'InterlockedExchange\(&Context->GpuIndependentSubqueue,\s*runtime->Ov2NoHazardLead \? 1 : 0\);',
                            worker, re.S)[0]
        self.assertLess(worker.index('runtime->Initdata.RenderSharedMemory.ComputeOwnQueue =\n'), worker.index(gate))
        self.assertEqual(worker.count('InterlockedExchange(&Context->GpuIndependentSubqueue, 0);'), 2)  # fail, stop
        life = LIFECYCLE.read_text()
        report = re.search(r'if \(InterlockedCompareExchange\(&context->GpuIndependentSubqueue, 0, 0\) != 0\)\s*'
                           r'info->Features \|= AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE;', life)[0]
        flags = re.search(r'#define ADMISSION_G4_COMPUTE_PARSE_FLAGS\(adapter\).*?: 0u\)',
                          (RENDER / 'include/render_admission.h').read_text(), re.S)[0]
        self.assertEqual(GPUVA.read_text().count('ADMISSION_G4_COMPUTE_PARSE_FLAGS(adapter)'), 3)
        self.assertNotIn('AppleAgxG4ParseComputeEx(', GPUVA.read_text())
        source = r'''
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include "apple_agx_win32_device_info.h"
#include "apple_agx_g4_submit.h"
typedef long LONG; typedef unsigned char BOOLEAN;
#define TRUE 1
#define FALSE 0
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o = *p; *p = v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) { LONG o = *p; if (o == c) *p = v; return o; }
typedef struct { volatile LONG GpuIndependentSubqueue; } ADMISSION_CONTEXT;
static int switch_on;
static BOOLEAN AdmissionPlatformSwitchEnabled(ADMISSION_CONTEXT *c, const void *name) { (void)c; (void)name; return (BOOLEAN)switch_on; }
#define L
''' + flags + r'''
static unsigned features(int q2c, int sw) {
  ADMISSION_CONTEXT ctx = {0}, *Context = &ctx, *context = &ctx, *adapter = &ctx;
  struct { BOOLEAN Ov2NoHazardLead; struct { struct { BOOLEAN ComputeOwnQueue; } RenderSharedMemory; } Initdata; } r = {0}, *runtime = &r;
  struct { unsigned Features; } out = {0}, *info = &out;
  runtime->Initdata.RenderSharedMemory.ComputeOwnQueue = (BOOLEAN)q2c; switch_on = sw;
  ''' + gate + '\n  ' + publish + '\n  ' + report + r'''
  assert(ADMISSION_G4_COMPUTE_PARSE_FLAGS(adapter) == (info->Features ? APPLE_AGX_G4_PARSE_INDEPENDENT_SUBQUEUE : 0u));
  assert(ADMISSION_G4_COMPUTE_PARSE_FLAGS((ADMISSION_CONTEXT *)NULL) == 0u);
  return info->Features;
}
int main(void) {
  assert(features(0, 0) == 0u && features(1, 0) == 0u && features(0, 1) == 0u);
  assert(features(1, 1) == AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE);
  assert((AGX_WIN32_DEVICE_FEATURES_KNOWN & AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE) &&
         AGX_WIN32_DEVICE_FEATURE_INDEPENDENT_SUBQUEUE == 0x2u && AGX_WIN32_DEVICE_INFO_VERSION == 3u);
  puts("OV2_FEATURE_OK");
  return 0;
}
'''
        code, out = cc(source, [])
        self.assertEqual(code, 0, out)
        self.assertIn('OV2_FEATURE_OK', out)

    def test_kick_wiring(self):
        worker = WORKER.read_text()
        kick = re.search(r'^static BOOLEAN AdmissionJobWindowKickWindows\(.*?^}', worker, re.M | re.S)[0]
        # decided under the lock with the barrier class of the kicked pair
        self.assertRegex(kick, r'barrier = AdmissionJobWindowBarrierEx\(s\.Running\.Kind, s\.Next\.Kind,\s*'
                               r'runtime->Depth2Capabilities\);\s*ov2 = AdmissionJobWindowOv2Refusal\('
                               r'runtime->Ov2NoHazardLead \? 1u : 0u,\s*barrier, &s\.Running, &s\.Next\);')
        # the stamp is read from the 3D firmware stamp the Barrier waits on,
        # and the waive stamp is (re)set with every kick, next to its class
        self.assertIn('config->D3.FirmwareStamp', kick)
        self.assertRegex(kick, r'runtime->Depth2KickBarrier = barrier;\s*runtime->Depth2WaiveStamp = waiveStamp;')
        self.assertLess(kick.index('ov2 = ADMISSION_JOB_WINDOW_OV2_STAMP;'), kick.index('runtime->Depth2WaiveStamp = waiveStamp;'))
        describe = re.search(r'^static VOID AdmissionJobWindowDescribeLocked\(.*?^}', worker, re.M | re.S)[0]
        self.assertIn('image->G4ComputeEnvelope.Native.VdmBarrier == APPLE_AGX_G4_BARRIER_NONE', describe)
        self.assertIn('job->Context = (unsigned long long)(ULONG_PTR)context;', describe)
        lead = lead_functions(worker)
        self.assertIn('AdmissionJobWindowOv2WaitValue(cls,\n        running->D3ExpectedStamp, runtime->Depth2WaiveStamp)', lead)
        self.assertEqual(worker.count('runtime->Depth2WaiveStamp = '), 2)  # kick, start

    def test_successor_ending_first_completes_in_fence_order(self):
        runtime = (SHARED / 'tests/apple_agx_g13_queue_runtime_test.c').read_text()
        source = COMPLETION.replace('@@RUNTIME@@', runtime)
        code, out = cc(source, [str(SHARED / 'src' / n) for n in
                                ('apple_agx_g13_queue_runtime.c', 'apple_agx_g13_codec.c')])
        self.assertEqual(code, 0, out)
        self.assertIn('OV2_COMPLETION_OK', out)


if __name__ == '__main__':
    unittest.main()
