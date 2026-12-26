"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The compositor diagnostic must join queue time to the exact observed latch,
never a stale interrupt or a periodic vsync. Otherwise it misattributes DWM
delivery gaps to DCP latency. Executes the production ISR with fake MMIO only.
"""
import unittest
import subprocess
import tempfile
from pathlib import Path
from test_scanout_vsync_replay import compile_and_run, function, ROOT


class ScanoutCadenceTests(unittest.TestCase):
    def test_deferred_queue_stamps_before_broker_and_skips_busy(self):
        # The timestamp must be there before the broker sees the command.
        compile_and_run(r"""
static ADMISSION_CONTEXT c; static ADMISSION_SCANOUT_RUNTIME r; static unsigned calls;
static APPLE_AGX_SCANOUT_BOOL w32(void*x,unsigned o,unsigned v){(void)x;
 if(o==APPLE_AGX_SCANOUT_MMIO_OFFSET+APPLE_AGX_SCANOUT_REG_COMMAND){
  assert(v==APPLE_AGX_SCANOUT_CMD_PRESENT&&r.PendingQueuedTime100ns==1234);++calls;}
 return 1;}
static APPLE_AGX_SCANOUT_BOOL w64(void*x,unsigned o,APPLE_AGX_SCANOUT_U64 v){(void)x;(void)o;(void)v;return 1;}
int main(void) {
 setup(&c,&r);
 (void)&finish_start; (void)&AdmissionScanoutTimerDpc; (void)&pending;
 r.Panel.Visible=1; r.Panel.PoolBytes=r.Panel.Scanout.PoolBytes=0x2000000;
 r.Panel.Scanout.NextSequence=99; r.Panel.Scanout.Io.Write32=w32; r.Panel.Scanout.Io.Write64=w64;
 assert(AppleAgxFixedPanelCommit(&r.Panel,0,0,2560,1600,10240,APPLE_AGX_SCANOUT_FORMAT_BGRA8888)==0);
 fakeNow=1234; r.DeferredFormat=APPLE_AGX_SCANOUT_FORMAT_BGRA8888;
 r.DeferredPrimaryAddress=0x123000; r.Panel.DeferredOffset=0x10000; r.Panel.DeferredValid=1;
 r.PresentGate=1; assert(AdmissionScanoutQueueDeferred(&c)==0 && !calls && r.Panel.DeferredValid);
 r.PresentGate=0; assert(AdmissionScanoutQueueDeferred(&c)==0);
 assert(calls==1 && r.PendingSequence==99 && r.PendingValid && r.PresentGate==1);
 assert(r.PendingPhysicalAddress==0x123000 && r.RetryKind==ADMISSION_SCANOUT_RETRY_V2 && r.RetrySequence==99);
 assert(AdmissionScanoutQueueDeferred(&c)==0 && calls==1);
 return 0;
}
""")

    def test_exact_latch_keeps_queue_timestamp_and_identity(self):
        compile_and_run(r"""
int main(void) {
 ADMISSION_CONTEXT c; ADMISSION_SCANOUT_RUNTIME r;
 setup(&c,&r);
 (void)&finish_start; (void)&AdmissionScanoutTimerDpc;
 pending(&r,2,0x1500000000ULL);
 r.PendingQueuedTime100ns=9000000;
 assert(AdmissionScanoutInterrupt(&c));
 assert(r.VsyncReceipt.Events[0].Kind==8);
 assert(r.VsyncReceipt.Events[0].Time100ns==9000000);
 assert(r.VsyncReceipt.Events[0].PendingSequence==2);
 assert(r.VsyncReceipt.Events[0].PendingAddress==0x1500000000ULL);
 assert(r.VsyncReceipt.Events[1].Kind==3);
 assert(r.VsyncReceipt.Events[1].Time100ns==10000000);
 assert(r.VsyncReceipt.Events[1].ActiveSequence==2);
 assert(!r.PendingQueuedTime100ns);
 assert(notifications==1 && last_address==0x1500000000ULL);
 return 0;
}
""")

    def test_stale_latch_and_timer_do_not_consume_queue_time(self):
        compile_and_run(r"""
int main(void) {
 ADMISSION_CONTEXT c; ADMISSION_SCANOUT_RUNTIME r;
 setup(&c,&r);
 (void)&finish_start; (void)&AdmissionScanoutTimerDpc;
 pending(&r,4,0x1500000000ULL);
 r.PendingQueuedTime100ns=9000000;
 latch=3;
 assert(AdmissionScanoutInterrupt(&c));
 assert(r.PendingQueuedTime100ns==9000000 && r.PendingValid);
 for(unsigned i=0;i<r.VsyncReceipt.EventCount;++i)
   assert(r.VsyncReceipt.Events[i].Kind!=8 && r.VsyncReceipt.Events[i].Kind!=3);
 irq=0; (void)AdmissionScanoutProcessInterrupt(&c,TRUE);
 assert(r.PendingQueuedTime100ns==9000000);
 irq=APPLE_AGX_SCANOUT_IRQ_LATCHED; latch=4;
 assert(AdmissionScanoutInterrupt(&c));
 unsigned queues=0,latches=0;
 for(unsigned i=0;i<r.VsyncReceipt.EventCount;++i) {
   queues+=r.VsyncReceipt.Events[i].Kind==8;
   latches+=r.VsyncReceipt.Events[i].Kind==3;
 }
 assert(queues==1 && latches==1 && notifications==1);
 return 0;
}
""")
