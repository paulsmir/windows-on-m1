"""An adapter reset must not leave CPU copies refused for the rest of the boot.

EXP3273/EXP3276: DxgkDdiResetFromTimeout at 22:03:09Z succeeded, and from then
on every 0x1000-byte download failed after 3 s with STATUS_DEVICE_BUSY,
predicate 62 (Wom1G3CopyPagingQuiescence: RecordsUnsubmitted 909, no queued
packet, no worker). Windows does not submit the paging it built before the
reset, nor the evictions it builds in the cleanup before
DxgkDdiRestartFromTimeout, but the driver kept counting both as pending.
"""
import importlib.util
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
SHARED = ROOT / 'drivers/apple-agx/shared'


def load(name):
    spec = importlib.util.spec_from_file_location('reset_discard_' + name, ROOT / f'tests/{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def function(source, name):
    match = re.search(r'_Use_decl_annotations_ \w+ ' + name + r'\(.*?^}', source, re.S | re.M)
    return match.group(0).replace('_Use_decl_annotations_', 'static') if match else ''


def receipt_type():
    match = re.search(r'typedef struct _ADMISSION_PAGING_DISCARD_RECEIPT.*?'
                      r'} ADMISSION_PAGING_DISCARD_RECEIPT;',
                      (RENDER / 'include/render_admission.h').read_text(), re.S)
    return match.group(0) if match else 'typedef struct { ULONG LastAtReset, LastAtRestart; } ADMISSION_PAGING_DISCARD_RECEIPT;'


FIELDS = '''
  ULONGLONG PagingDiscardedSeq;
  ADMISSION_PAGING_DISCARD_RECEIPT PagingDiscard;
'''

RESET_STUBS = r'''
#define InterlockedExchangeAdd(p,v) __sync_fetch_and_add((p),(v))
#include "apple_agx_g3_copy_gate.h"
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xc00000a3)
typedef struct { UINT NodeOrdinal,EngineOrdinal,LastAbortedFenceId; } DXGKARG_RESETENGINE;
#define ADMISSION_GPU_RESET_ADAPTER 2
static unsigned reset_engines,scanout_paused,discard_receipts;
static void AdmissionPlatformRuntimeTdrHaltObserve(ADMISSION_CONTEXT *c,int *o){(void)c;(void)o;}
static NTSTATUS AdmissionScanoutSetTimelinePaused(ADMISSION_CONTEXT *c,int p){(void)c;scanout_paused=(unsigned)p;return 0;}
static NTSTATUS AdmissionResetEngineEntry(ADMISSION_CONTEXT *c,DXGKARG_RESETENGINE *r,unsigned e){
  (void)c;assert(e==ADMISSION_GPU_RESET_ADAPTER&&r->NodeOrdinal==reset_engines);++reset_engines;return 0;}
static void AdmissionRecordPagingDiscard(ADMISSION_CONTEXT *c){(void)c;++discard_receipts;}
'''

# The mapping lookup and the receipts are stubs; the copy escape, the process
# lookup, the quiescence rule and the reset and restart DDIs are the driver's.
COPY_STUBS = r'''
static APPLE_AGX_GPUVA_G3_LOGICAL_PTE ptes[16];
static ADMISSION_OPEN_ALLOCATION *open_allocation;
static const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *AdmissionG3CopyPte(const ADMISSION_G3_PROCESS *p,ULONGLONG va){
  (void)p;return va>=0x10000&&va<0x20000 ? &ptes[(va-0x10000)>>12] : NULL;}
static BOOLEAN AdmissionG3CaptureCopyQueryFailure(ADMISSION_CONTEXT *a,ADMISSION_G3_PROCESS *p,
    ADMISSION_RENDER_CONTEXT *c,const APPLE_AGX_G3_COPY_REQUEST *q,ULONG predicate,NTSTATUS status,
    BOOLEAN l,ULONGLONG f,ULONGLONG n,APPLE_AGX_GPUVA_G3_WALK_FAILURE *w,ADMISSION_ALLOCATION_HANDLE *h){
  (void)a;(void)p;(void)c;(void)q;(void)l;(void)f;(void)n;(void)w;(void)h;
  fprintf(stderr,"query refused: predicate %u status %08x\n",(unsigned)predicate,(unsigned)status);return FALSE;}
static void AdmissionG3TraceUpload(ADMISSION_G3_STATE *s,ADMISSION_G3_PROCESS *p,ULONGLONG v,ULONG n,const UCHAR *d){
  (void)s;(void)p;(void)v;(void)n;(void)d;}
static void AdmissionRecordG3CopyQueryFailure(ADMISSION_CONTEXT *a){(void)a;}
static void AdmissionRecordG3LeafHistory(ADMISSION_CONTEXT *a){(void)a;}
static void AdmissionRecordG3CopyTransferFailure(ADMISSION_CONTEXT *a){(void)a;}
static PVOID acquire(const DXGKARGCB_GETHANDLEDATA *q,HANDLE *ref){(void)q;*ref=open_allocation;return open_allocation;}
static VOID release(DXGKARGCB_RELEASEHANDLEDATA ref){(void)ref;}
'''

DOWNLOAD = r'''
int main(void){
  static ADMISSION_CONTEXT a;static ADMISSION_G3_STATE state;
  static ADMISSION_G3_PROCESS p;static ADMISSION_DEVICE d;static ADMISSION_RENDER_CONTEXT c;
  static ADMISSION_ALLOCATION_HANDLE allocation;static ADMISSION_OPEN_ALLOCATION opened;
  static APPLE_AGX_G3_COPY_REQUEST q;DXGKARG_ESCAPE escape={0};
  assert(posix_memalign((void **)&local_cpu,0x4000,(size_t)local_bytes)==0);
  a.Started=TRUE;a.PhysicalDeviceObject=(PDEVICE_OBJECT)1;a.GpuvaG3State=&state;
  InitializeListHead(&state.Processes);
  a.LiveAdditivePaging=1;a.SchedulerInitialized=1;a.PagingScheduler.LastSubmittedFence=0x75601;
  /* EXP3273: 909 records built, then the adapter reset; the cleanup builds
   * evictions whose content the reset already lost. */
  AdmissionPagingNoteEncoded(&a,909u);a.PagingRecordSeq=909;
  assert(AdmissionDdiResetFromTimeout(&a)==STATUS_SUCCESS && reset_engines==2 && scanout_paused);
  AdmissionPagingNoteEncoded(&a,5u);a.PagingRecordSeq=914;
  assert(AdmissionDdiRestartFromTimeout(&a)==STATUS_SUCCESS && !scanout_paused);
  /* A process, device, context and allocation made after the reset. */
  p.Magic=ADMISSION_G3_PROCESS_MAGIC;p.Graph.Created=1;p.Graph.ProcessId=7;p.Graph.ProcessGeneration=1;p.Graph.MappingGeneration=0x555;
  InsertTailList(&state.Processes,&p.Link);p.Contexts=&c;
  d.Object.Adapter=&a.ObjectAdapter;d.Object.Magic=ADMISSION_OBJECT_DEVICE_MAGIC;
  c.Object.Device=&d.Object;c.Object.Magic=ADMISSION_OBJECT_CONTEXT_MAGIC;c.Win32Transport=TRUE;c.GpuvaG3Process=&p;
  allocation.Object.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;allocation.Object.Description.Size=0x10000;
  allocation.Object.Description.Type=ADMISSION_WIN32_ALLOCATION_GPU_LOCAL;
  allocation.Win32ClassId=1;allocation.Win32Flags=15;
  opened.Magic=ADMISSION_OPEN_ALLOCATION_MAGIC;opened.Device=&d;opened.Allocation=&allocation.Object;
  opened.RuntimeAllocation=0x400018c0u;opened.Win32ClassId=1;opened.Win32Flags=15;open_allocation=&opened;
  a.Interface.DxgkCbAcquireHandleData=acquire;a.Interface.DxgkCbReleaseHandleData=release;
  for(unsigned i=0;i<16;++i){ptes[i].Flags=APPLE_AGX_GPUVA_G3_VALID;ptes[i].SegmentId=ADMISSION_MEMORY_LOCAL_SEGMENT;
    ptes[i].Allocation=(ULONGLONG)(ULONG_PTR)&allocation;ptes[i].AllocationOffset=i*0x1000u;
    ptes[i].GuestIpa=local_ipa+0x100000+i*0x1000u;}
  for(unsigned i=0;i<0x1000u;++i) local_cpu[0x100000+i]=(unsigned char)(i*7+1);
  escape.hDevice=&d;escape.hContext=&c;escape.hKmdProcessHandle=&p;
  escape.pPrivateDriverData=&q;escape.PrivateDriverDataSize=sizeof(q);
  q.Magic=APPLE_AGX_G3_COPY_MAGIC;q.Version=1;q.Bytes=sizeof(q);q.Allocation=0x400018c0u;q.GpuVa=0x10000;
  q.Operation=APPLE_AGX_G3_COPY_QUERY;
  assert(AdmissionGpuvaG3CopyEscape(&a,&escape)==STATUS_SUCCESS && q.MappingGeneration==0x555);
  q.Operation=APPLE_AGX_G3_COPY_DOWNLOAD;q.TransferBytes=0x1000;
  { NTSTATUS after=AdmissionGpuvaG3CopyEscape(&a,&escape);
    if(after!=STATUS_SUCCESS) {
      fprintf(stderr,"download after the reset: status %08x predicate %u after %u waits\n",
              (unsigned)after,(unsigned)a.G3CopyTransferFailure.Predicate,replay_delay_calls);
      return 3;
    } }
  for(unsigned i=0;i<0x1000u;++i) assert(q.Data[i]==(unsigned char)(i*7+1));
  assert(!replay_delay_calls);
  assert(a.PagingDiscard.LastAtReset==909u && a.PagingDiscard.LastAtRestart==5u && discard_receipts==1u);
  /* New paging work still holds the copy back until Windows submits it. */
  AdmissionPagingNoteEncoded(&a,1u);
  assert(AdmissionGpuvaG3CopyEscape(&a,&escape)==STATUS_DEVICE_BUSY && replay_delay_calls==3000u);
  assert(a.G3CopyTransferFailure.Predicate==62u);
  puts("RESET DOWNLOAD: PASS");return 0;
}
'''

LATE = r'''
static ADMISSION_CONTEXT late;
static NTSTATUS submit(unsigned fence,unsigned long long seq){
 ADMISSION_PAGING_RECORD r;DXGKARG_SUBMITCOMMAND a={NULL,fence,{0},0};
 memcpy(&r,record,sizeof(r));r.Seq=seq;
 NTSTATUS s=AdmissionCpuQueueSubmit(&late,&a,ADMISSION_CPU_PACKET_PAGING,&r,sizeof(r));
 assert(!lock_depth);return s;
}
static void finish(unsigned fence){
 assert(late.PagingPending&&late.PagingFence==fence);
 assert(AppleAgxSchedulerCompleteActiveFence(&late.Scheduler,0,0,fence));
 late.PagingPending=0;late.DispatchedFence=0;
}
int main(void){
 late.Started=late.SchedulerInitialized=1;late.PagingWorkItem=&late;
 AppleAgxSchedulerInitialize(&late.Scheduler);AdmissionRenderPacketInitialize(&late.RenderPacket);
 AdmissionPagingNoteEncoded(&late,1u);late.PagingRecordSeq=5;
 AdmissionPagingDiscardUnsubmitted(&late,FALSE);
 assert(late.PagingRecordsUnsubmitted==0&&late.PagingDiscardedSeq==5&&AdmissionPagingQuiescent(&late));
 /* Record 6 is built after the reset; Windows then submits old record 5. */
 AdmissionPagingNoteEncoded(&late,1u);late.PagingRecordSeq=6;
 assert(submit(1,5)==STATUS_SUCCESS);finish(1);
 assert(late.PagingRecordsUnsubmitted==1&&!AdmissionPagingQuiescent(&late));
 assert(submit(2,6)==STATUS_SUCCESS&&!AdmissionPagingQuiescent(&late));finish(2);
 assert(late.PagingRecordsUnsubmitted==0&&AdmissionPagingQuiescent(&late));
 return 0;
}
'''


class PagingResetDiscard(unittest.TestCase):
    def test_a_new_process_downloads_4k_after_an_adapter_reset(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? The EXP3273 state:
        the real copy escape, the real quiescence rule and the real reset and
        restart DDIs, with 909 paging records built before the reset."""
        m1n1 = Path(os.environ.get('AGX_M1N1_SOURCE', str(ROOT / 'm1n1_windows'))) / 'src'
        if not (m1n1 / 'hv_agx_gpuva_v5.c').is_file():
            self.skipTest('m1n1_windows is uninitialized (set AGX_M1N1_SOURCE)')
        g3 = (RENDER / 'src/gpuva_g3_windows.c').read_text()
        queue = (RENDER / 'src/work_queue_windows.c').read_text()
        scheduler = (RENDER / 'src/scheduler_windows.c').read_text()
        body = load('g3_vidmm_replay').body
        shim = (ROOT / 'tests/g3_vidmm_replay_shim.h').read_text()
        start = shim.index('static BOOLEAN AdmissionPagingQuiescent(')
        end = shim.index('\n', shim.index('static void AdmissionPagingNoteEncoded(')) + 1
        shim = shim[:start] + shim[end:]
        old = '  int SchedulerLock,Scheduler,PagingLock;\n'
        self.assertEqual(shim.count(old), 1)
        shim = shim.replace(old, '''  int SchedulerLock,PagingLock;
  struct {UINT CompletedFence,LastSubmittedFence,LastAbortedFence;} Scheduler,PagingScheduler;
  struct {int HaltObserve;} GpuReset;
  volatile LONG PagingAdapterResetting,SchedulerInitialized,PagingCallbacksActive;
  ULONG PagingNodeCount,LiveAdditivePaging;
''' + FIELDS)
        cut = shim.index('struct _ADMISSION_CONTEXT {')
        shim = shim[:cut] + receipt_type() + '\n' + shim[cut:]
        quiescence = g3.index('typedef struct _ADMISSION_G3_COPY_PAGING_QUIESCENCE')
        copy = g3[quiescence:g3.index('NTSTATUS AdmissionGpuvaG3CopyEscape', quiescence)]
        source = '\n'.join((
            shim, RESET_STUBS, COPY_STUBS,
            *(function(queue, n) for n in ('AdmissionPagingQuiescent', 'AdmissionPagingNoteEncoded',
                                           'AdmissionPagingDiscardUnsubmitted')),
            *(function(scheduler, n) for n in ('AdmissionDdiResetFromTimeout',
                                               'AdmissionDdiRestartFromTimeout')),
            body(g3, 'AdmissionGpuvaG3FindProcess'), copy,
            body(g3, 'AdmissionGpuvaG3CopyEscape'), DOWNLOAD))
        with tempfile.TemporaryDirectory(prefix='reset-discard-') as tmp:
            program, binary = Path(tmp) / 'download.c', Path(tmp) / 'download'
            program.write_text(source)
            # The broker headers include the shared ones by relative path.
            shutil.copytree(m1n1, Path(tmp) / 'm1n1/src')
            (Path(tmp) / 'drivers/apple-agx').mkdir(parents=True)
            (Path(tmp) / 'drivers/apple-agx/shared').symlink_to(SHARED.resolve())
            subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-O1', '-g',
                            '-Wno-unused-function', '-Wno-multichar', '-Wno-undefined-internal',
                            '-fsanitize=address,undefined',
                            '-I', str(ROOT / 'tests'), '-I', str(Path(tmp) / 'm1n1/src'),
                            '-I', str(SHARED / 'include'),
                            '-idirafter', str(RENDER / 'include'), str(program),
                            str(SHARED / 'src/apple_agx_gpuva_g3_graph.c'),
                            str(SHARED / 'src/apple_agx_gpuva_broker_v5_client.c'),
                            '-o', str(binary)], check=True)
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60,
                                 env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_a_late_submission_does_not_hide_newer_work(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A record written
        off by the reset and submitted later must not cancel the count of a
        record built after it, or a CPU copy runs before that paging work."""
        base = load('test_g4_paging_submit_containment')
        header = (RENDER / 'include/render_admission.h').read_text()
        packet = re.search(r'typedef struct _ADMISSION_CPU_PACKET.*?} ADMISSION_CPU_PACKET;',
                           header, re.S).group(0)
        queue = (RENDER / 'src/work_queue_windows.c').read_text()
        shim = base.SHIM.replace('/*PACKET*/', packet)
        cut = shim.index('typedef struct _ADMISSION_CONTEXT {')
        extra = '' if 'PagingDiscardedSeq' in shim else ' ULONGLONG PagingDiscardedSeq;'
        extra += ' ADMISSION_PAGING_DISCARD_RECEIPT PagingDiscard; long long PagingRecordSeq;\n'
        shim = shim[:cut] + receipt_type() + '\n' + shim[cut:].replace(
            ' void *PagingWorkItem;\n', ' void *PagingWorkItem;\n' + extra, 1)
        body = (shim + 'static const unsigned char record[] = {' +
                ','.join('0x%02x' % b for b in base.EXP1980_RECORD) + '};\n' +
                '\n'.join(base.function(queue, n) for n in (
                    'AdmissionPagingNoteEncoded', 'AdmissionCpuQueueSubmit',
                    'AdmissionDispatchQueuedWork', 'AdmissionPagingQuiescent',
                    'AdmissionPagingDiscardUnsubmitted')) + LATE)
        with tempfile.TemporaryDirectory() as tmp:
            program, binary = Path(tmp) / 'late.c', Path(tmp) / 'late'
            program.write_text(body)
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wno-everything',
                            '-fsanitize=address,undefined',
                            '-I', str(RENDER / 'include'), '-I', str(SHARED / 'include'),
                            str(program), str(SHARED / 'src/apple_agx_scheduler.c'),
                            str(RENDER / 'src/render_submission.c'),
                            str(RENDER / 'src/render_paging.c'), '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
