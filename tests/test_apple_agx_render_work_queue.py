"""Exercise real Windows queue/retirement functions with a reentrant OS callback."""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT/'drivers/apple-agx/render-admission'
SHARED = ROOT/'drivers/apple-agx/shared'


class WorkQueueTests(unittest.TestCase):
    def test_active_render_consecutive_copies_and_reentrant_completion(self):
        paging=(RENDER/'src/paging_windows.c').read_text()
        scheduler=(RENDER/'src/scheduler_windows.c').read_text()
        header=(RENDER/'include/render_admission.h').read_text()
        def function(source,name):
            return re.search(r'_Use_decl_annotations_ (?:NTSTATUS|BOOLEAN|VOID|void) '+name+r'\(.*?^}',source,re.S|re.M).group(0)
        packet=re.search(r'typedef struct _ADMISSION_CPU_PACKET.*?} ADMISSION_CPU_PACKET;',header,re.S).group(0)
        discard=re.search(r'typedef struct _ADMISSION_PAGING_DISCARD_RECEIPT.*?} ADMISSION_PAGING_DISCARD_RECEIPT;',header,re.S).group(0)
        retire=re.search(r'static __inline VOID AdmissionContextRetireFence\(.*?^}',header,re.S|re.M).group(0)
        entry=re.search(r'static NTSTATUS AdmissionResetEngineEntry\(.*?^}',scheduler,re.S|re.M).group(0)
        shim=r'''
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <assert.h>
#include "apple_agx_scheduler.h"
#include "render_submission.h"
#include "render_paging.h"
#include "render_present.h"
#include "render_gpu_fault.h"
#include "render_gdi_job.h"
#define _Use_decl_annotations_
#define __declspec(x)
#define __inline inline
#define ADMISSION_MAX_PAGING_RECORDS 64u
#define ADMISSION_PRESENT_BLT_DMA_MAX 4096u
#define ADMISSION_CPU_PACKET_PAGING 1u
#define ADMISSION_CPU_PACKET_PRESENT 2u
#define ADMISSION_CPU_PACKET_NOP 3u
#define ADMISSION_CPU_PACKET_GDI 4u
#define ADMISSION_SCHEDULER_NODE 0u
#define ADMISSION_SCHEDULER_ENGINE 0u
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_PENDING 1
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_DEVICE_BUSY (-2)
#define STATUS_INVALID_DEVICE_STATE (-3)
#define STATUS_DEVICE_HARDWARE_ERROR (-4)
#define PAGED_CODE() ((void)0)
#define NT_SUCCESS(x) ((x)>=0)
#define IO_NO_INCREMENT 0
#define DelayedWorkQueue 0
#define RtlCopyMemory memcpy
typedef void VOID;
typedef void *PVOID;
typedef uint32_t UINT,ULONG;
typedef unsigned long long ULONGLONG;
typedef long long LONGLONG;
typedef union {LONGLONG QuadPart;} LARGE_INTEGER;
#define C_ASSERT(e) _Static_assert(e,#e)
typedef uintptr_t ULONG_PTR;
typedef int32_t LONG,NTSTATUS;
typedef int BOOLEAN,KIRQL;
typedef unsigned char UCHAR;
typedef struct _ADMISSION_RENDER_CONTEXT {struct {unsigned FenceOutstanding;} Object;} ADMISSION_RENDER_CONTEXT;
/*PACKET*/
typedef struct _ADMISSION_CONTEXT ADMISSION_CONTEXT;
typedef struct _INTERRUPT_DATA {int InterruptType;struct {UINT SubmissionFenceId,NodeOrdinal,EngineOrdinal;} DmaCompleted;
 struct {UINT PreemptionFenceId,LastCompletedFenceId,NodeOrdinal,EngineOrdinal;} DmaPreempted;} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
enum {DXGK_INTERRUPT_DMA_COMPLETED=1,DXGK_INTERRUPT_DMA_PREEMPTED};
#define _In_
#define _Inout_
struct _ADMISSION_CONTEXT {
 int Started,InterfaceValid,PagingLock,SchedulerLock,PagingIdle;
 volatile LONG SchedulerInitialized,SchedulerFaulted,SchedulerDpcPending,RenderDpcFence;
 volatile LONG PagingStopping,PagingPending,PagingDpcPending,PresentTransferState;
 volatile LONG PagingWorkersActive,PagingDpcsActive;
 volatile LONG PagingRecordsUnsubmitted;ULONGLONG PagingDiscardedSeq,PagingRecordSeq;ADMISSION_PAGING_DISCARD_RECEIPT PagingDiscard;
 void *PagingWorkItem;
 ULONG CpuQueueHead,CpuQueueCount,DispatchedFence,PresentCopyBytes,PagingRecordCount;
 ADMISSION_RENDER_CONTEXT *PresentCopyContext;
 ULONG PagingFence,PagingLastSubmittedFence,PagingLastCompletedFence;
 /* 99cf00cbd: CPU paging on its own node; LiveAdditivePaging 0 keeps node 0. */
 UCHAR LiveAdditivePaging;ULONG PagingNodeHead,PagingNodeCount,PagingNodeDispatchedFence,PagingActiveNode;
 APPLE_AGX_SCHEDULER PagingScheduler;ADMISSION_CPU_PACKET PagingNodeQueue[64];
 volatile LONG PagingAdapterResetting,PagingCallbacksActive;
 LONGLONG PagingDispatchQpc,PagingNotifyQpc;struct {int QueueToDispatch,NotifyToDpc;} PagingProfile;
 ULONG PreemptBeganMs,PreemptBeganFence;ADMISSION_GPU_RESET_RECEIPT GpuReset;
 ULONG G4PendingCount,G4PendingHead;struct {int State;ULONG Fence;} G4Pending[4];
 NTSTATUS PagingCompletionStatus;
 struct {ULONG Fence,NotifyDpc;} PresentTransferReceipt;
 APPLE_AGX_SCHEDULER Scheduler;
 ADMISSION_RENDER_PACKET RenderPacket;
 int BackendImage;
 ADMISSION_CPU_PACKET CpuQueue[64];
 ULONG GdiLostFence;volatile LONG GdiLostReporting;ULONG GdiCpuBytes;ADMISSION_GDI_SUBMISSION GdiCpuJob;volatile LONG GdiJobs[AdmissionGdiJobCounters];
 UCHAR PresentCopyCommand[4096];ADMISSION_PAGING_RECORD PagingRecords[64];
 struct {void *DeviceHandle;void (*DxgkCbNotifyDpc)(void *);
  NTSTATUS (*DxgkCbSynchronizeExecution)(void *,BOOLEAN (*)(void *),void *,ULONG,BOOLEAN *);
  void (*DxgkCbNotifyInterrupt)(void *,const struct _INTERRUPT_DATA *);BOOLEAN (*DxgkCbQueueDpc)(void *);} Interface;
};
typedef struct {unsigned SubmissionFenceId,NodeOrdinal;void *hContext;struct {unsigned Resubmission:1;} Flags;} DXGKARG_SUBMITCOMMAND;
typedef struct {unsigned PreemptionFenceId,NodeOrdinal,EngineOrdinal;union {unsigned Value;} Flags;} DXGKARG_PREEMPTCOMMAND;
typedef struct {unsigned NodeOrdinal,EngineOrdinal,LastAbortedFenceId;} DXGKARG_RESETENGINE;
typedef void *HANDLE;
static int lock_depth,cpu_launches,render_launches,platform_busy,inject_submission,finish_during_attempt;
#define RtlZeroMemory(p,n) memset(p,0,n)
static ULONG interrupts[16],interrupt_count,dpcs_queued;
static unsigned preemption_notified,preemption_completed,released_backend;
/* What another CPU does between the unlock and the report. */
static void (*meanwhile)(ADMISSION_CONTEXT *);
static void notify_interrupt(void *h,const DXGKARGCB_NOTIFY_INTERRUPT_DATA *d){(void)h;assert(!lock_depth);
 if(d->InterruptType==DXGK_INTERRUPT_DMA_PREEMPTED){
  preemption_notified=d->DmaPreempted.PreemptionFenceId;preemption_completed=d->DmaPreempted.LastCompletedFenceId;return;}
 assert(d->InterruptType==DXGK_INTERRUPT_DMA_COMPLETED && !d->DmaCompleted.NodeOrdinal && interrupt_count<16);interrupts[interrupt_count++]=d->DmaCompleted.SubmissionFenceId;}
static BOOLEAN queue_dpc(void *h){(void)h;++dpcs_queued;return 1;}
static NTSTATUS synchronize(void *h,BOOLEAN (*f)(void *),void *o,ULONG m,BOOLEAN *r){
 void (*other)(ADMISSION_CONTEXT *)=meanwhile;(void)m;assert(!lock_depth);meanwhile=NULL;if(other)other(h);*r=f(o);return 0;}
static int InterlockedCompareExchange(volatile LONG *p,LONG value,LONG expected){LONG old=*p;if(old==expected)*p=value;return old;}
static int InterlockedExchange(volatile LONG *p,LONG value){LONG old=*p;*p=value;return old;}
static int InterlockedIncrement(volatile LONG *p){return ++*p;}
static int InterlockedDecrement(volatile LONG *p){return --*p;}
static int InterlockedExchangeAdd(volatile LONG *p,LONG value){LONG old=*p;*p+=value;return old;}
static void KeAcquireSpinLock(int *p,KIRQL *irql){(void)p;*irql=2;++lock_depth;}
static void KeReleaseSpinLock(int *p,KIRQL irql){(void)p;(void)irql;--lock_depth;}
static void KeAcquireSpinLockAtDpcLevel(int *p){(void)p;++lock_depth;}
static void KeReleaseSpinLockFromDpcLevel(int *p){(void)p;--lock_depth;}
static LARGE_INTEGER KeQueryPerformanceCounter(void *f){LARGE_INTEGER q={0};(void)f;return q;}
#define AdmissionPagingProfileAdd(a,b) ((void)(a),(void)(b))
enum {AdmissionG4PendingQueued=1};
static void KeClearEvent(int *p){*p=0;}
static void KeSetEvent(int *p,int n,int w){(void)n;(void)w;*p=1;}
static void AdmissionPagingQueueActive(ADMISSION_CONTEXT *c){assert(!lock_depth);assert(c->PagingPending);++cpu_launches;}
static int AdmissionPlatformRuntimeSubmit(ADMISSION_CONTEXT *c){(void)c;assert(!lock_depth);
 if(platform_busy){if(finish_during_attempt){platform_busy=0;finish_during_attempt=0;}return 0;}++render_launches;return 1;}
static int AdmissionPlatformRuntimeReady(ADMISSION_CONTEXT *c){(void)c;return !platform_busy;}
static void AdmissionPlatformRecordPostDpcHealth(ADMISSION_CONTEXT *c,unsigned fence){(void)c;(void)fence;}
#define AdmissionPlatformRenderWorkerScheduled(c) ((void)(c),0)
static int AdmissionBackendImageReleaseSubmission(int *image,unsigned fence){(void)image;released_backend=fence;return 1;}
#define AdmissionGdiReceiptDpcWindows(c,f) ((void)(c),(void)(f))
#define AdmissionTerminalReceiptDpcWindows(c,f) ((void)(c),(void)(f))
static uint64_t KeQueryInterruptTime(void){return 0;}
/* No job is active in these cases: the quiescence has nothing to wait for. */
static NTSTATUS AdmissionResetQuiesceActive(ADMISSION_CONTEXT *c,ULONG *unsubmitted){assert(!c->Scheduler.ActiveFence);*unsubmitted=0;return 0;}
/* A valid preemption is never refused. */
#define AdmissionSchedulerRecordPreemptRefusalLocked(c,p,x,a,q) assert(!"refused preemption")
#define ADMISSION_GPU_RESET_ENGINE 1u
#define AdmissionResetEngineRecorded(a,r,e) ((void)(e),AdmissionResetEngineInternal(a,r))
/*RETIRE*/
void AdmissionPagingWorker(void){}
#define IoQueueWorkItem(a,b,c,d) ((void)(a),(void)(b),(void)(c),AdmissionPagingQueueActive(d))
void AdmissionDispatchQueuedWork(ADMISSION_CONTEXT *Context);
void AdmissionSchedulerEndLostFence(ADMISSION_CONTEXT *Context);
'''.replace('/*PACKET*/',discard+packet).replace('/*RETIRE*/',retire)
        cases=r'''
static void notify_dpc(void *opaque){
 ADMISSION_CONTEXT *c=opaque;DXGKARG_SUBMITCOMMAND a={13,0,NULL,{0}};unsigned char data[4]={0xd1};
 assert(lock_depth==0);
 assert(c->PagingPending==0 && c->PresentCopyBytes==0 && c->PagingRecordCount==0);
 if(inject_submission){inject_submission=0;assert(AdmissionPagingSubmitPresent(c,&a,data,4)==0);}
}
/* Another CPU while a lost fence is taken and not yet reported. */
static int launches_before;static ULONG reports_before;static unsigned meanwhile_fence;
static void other_submits(ADMISSION_CONTEXT *c){
 DXGKARG_SUBMITCOMMAND a={0};a.SubmissionFenceId=meanwhile_fence;c->PagingStopping=0;
 assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_NOP,NULL,0)==0);AdmissionSchedulerDpc(c);
 assert(cpu_launches==launches_before && c->CpuQueueCount==1 && interrupt_count==reports_before);}
static void other_preempts(ADMISSION_CONTEXT *c){
 DXGKARG_PREEMPTCOMMAND p={0};p.PreemptionFenceId=meanwhile_fence;preemption_notified=0;
 assert(AdmissionDdiPreemptCommand(c,&p)==0);AdmissionSchedulerDpc(c);
 assert(!preemption_notified && !c->SchedulerFaulted);}
static void other_loses(ADMISSION_CONTEXT *c){
 DXGKARG_SUBMITCOMMAND a={0};a.SubmissionFenceId=meanwhile_fence;
 assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0);AdmissionSchedulerDpc(c);
 assert(c->GdiLostFence==meanwhile_fence && interrupt_count==reports_before);}
static void other_resets(ADMISSION_CONTEXT *c){
 DXGKARG_RESETENGINE r={0};assert(AdmissionResetEngineInternal(c,&r)==0 && r.LastAbortedFenceId==meanwhile_fence);}
#define LOSE(fence) do {c->PagingStopping=1;a.SubmissionFenceId=(fence);reports_before=interrupt_count;launches_before=cpu_launches; \
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0);c->PagingStopping=0;} while(0)
#define RUN_PAGING_DPC(c) do { AdmissionPagingDpc(c); notify_dpc(c); } while(0)
int main(void){
 ADMISSION_CONTEXT *c=calloc(1,sizeof(*c));assert(c);
 DXGKARG_SUBMITCOMMAND a={11,0,NULL,{0}};unsigned char b[4]={0xb1},d[4]={0xc1};
 ADMISSION_RENDER_CONTEXT presentContext={{0}};
 ADMISSION_PRESENT_BLT_COMMAND gpuvaPresent={0};
 gpuvaPresent.Magic=ADMISSION_PRESENT_BLT_MAGIC;
 gpuvaPresent.Version=ADMISSION_PRESENT_BLT_GPUVA_VERSION;
 gpuvaPresent.ContextToken=(unsigned long long)(uintptr_t)&presentContext;
 c->Started=c->InterfaceValid=c->SchedulerInitialized=1;c->PagingWorkItem=c;
 c->Interface.DeviceHandle=c;c->Interface.DxgkCbNotifyDpc=notify_dpc;
 c->Interface.DxgkCbSynchronizeExecution=synchronize;c->Interface.DxgkCbNotifyInterrupt=notify_interrupt;c->Interface.DxgkCbQueueDpc=queue_dpc;
 AppleAgxSchedulerInitialize(&c->Scheduler);AdmissionRenderPacketInitialize(&c->RenderPacket);
 assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,10));
 assert(AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,10));c->DispatchedFence=10;
 assert(AdmissionPagingSubmitPresent(c,&a,b,4)==0); /* old code failed BUSY after queue mutation */
 a.SubmissionFenceId=12;assert(AdmissionPagingSubmitPresent(c,&a,d,4)==0);
 b[0]=0;d[0]=0;
 assert(cpu_launches==0 && c->CpuQueueCount==2 && c->Scheduler.ActiveFence==10);
 assert(c->Scheduler.QueuedFence==11 && c->Scheduler.LastSubmittedFence==12);
 assert(AdmissionSchedulerRecordCompletion(c,10));AdmissionDispatchQueuedWork(c);
 assert(cpu_launches==1 && c->Scheduler.ActiveFence==11 && c->PresentCopyCommand[0]==0xb1);
 assert(c->CpuQueueCount==1 && c->PagingPending==1);
 assert(AdmissionSchedulerRecordCompletion(c,11));
 c->PagingDpcPending=1;c->PagingCompletionStatus=0;
 c->PresentTransferState=3;c->PresentTransferReceipt.Fence=11;inject_submission=1;
 RUN_PAGING_DPC(c); /* adapter DPC notification immediately submits another packet */
 assert(c->PresentTransferReceipt.NotifyDpc==1 && c->PresentTransferState==4);
 assert(cpu_launches==2 && c->Scheduler.ActiveFence==12 && c->PresentCopyCommand[0]==0xc1);
 assert(c->PagingPending==1 && c->CpuQueueCount==1); /* old cleanup must not clear new packet */
 assert(AdmissionSchedulerRecordCompletion(c,12));c->PagingDpcPending=1;c->PagingCompletionStatus=0;
 RUN_PAGING_DPC(c);AdmissionDispatchQueuedWork(c);
 assert(cpu_launches==3 && c->Scheduler.ActiveFence==13 && c->PresentCopyCommand[0]==0xd1);
 assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,14));
 c->RenderPacket.State=AdmissionRenderPacketQueued;c->RenderPacket.Description.Fence=14;
 AdmissionDispatchQueuedWork(c);assert(render_launches==0);
 assert(AdmissionSchedulerRecordCompletion(c,13));c->PagingDpcPending=1;c->PagingCompletionStatus=0;
 platform_busy=1;RUN_PAGING_DPC(c);AdmissionDispatchQueuedWork(c);
 assert(render_launches==0 && c->DispatchedFence==0);
 platform_busy=0;AdmissionDispatchQueuedWork(c);AdmissionDispatchQueuedWork(c);
 assert(render_launches==1 && c->DispatchedFence==14 && c->CpuQueueCount==0);
 assert(AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,14));c->RenderPacket.State=AdmissionRenderPacketActive;
 a.SubmissionFenceId=15;a.hContext=&presentContext;
 assert(AdmissionPagingSubmitPresent(c,&a,&gpuvaPresent,sizeof(gpuvaPresent))==0);
 assert(presentContext.Object.FenceOutstanding==15);
 DXGKARG_PREEMPTCOMMAND preempt={100,0,0,{0}};
 assert(AdmissionDdiPreemptCommand(c,&preempt)==0);
 assert(presentContext.Object.FenceOutstanding==0);
 assert(c->CpuQueueCount==0 && c->Scheduler.QueuedFence==0 && c->Scheduler.ActiveFence==14);
 assert(!c->SchedulerFaulted && !preemption_notified);
 assert(AppleAgxSchedulerCompleteActiveFence(&c->Scheduler,0,0,14));
 assert(AppleAgxSchedulerObserveBoundaryCompletion(&c->Scheduler,0,0,14));
 c->RenderPacket.State=AdmissionRenderPacketEmpty;
 c->RenderDpcFence=14;c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);
 assert(preemption_notified==100 && preemption_completed==14 && c->DispatchedFence==0);
 a.SubmissionFenceId=16;assert(AdmissionPagingSubmitPresent(c,&a,b,4)==0);
 assert(AdmissionSchedulerRecordCompletion(c,16));c->PagingDpcPending=1;c->PagingCompletionStatus=0;
 RUN_PAGING_DPC(c);
 ADMISSION_RENDER_CONTEXT renderContext={{17}};
 assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,17));c->RenderPacket.State=AdmissionRenderPacketQueued;
 c->RenderPacket.Description.Fence=17;c->RenderPacket.Description.ContextToken=(unsigned long long)(uintptr_t)&renderContext;
 platform_busy=1;a.SubmissionFenceId=18;
 assert(AdmissionPagingSubmitPresent(c,&a,&gpuvaPresent,sizeof(gpuvaPresent))==0);
 assert(presentContext.Object.FenceOutstanding==18);
 DXGKARG_RESETENGINE reset={0};assert(AdmissionDdiResetEngine(c,&reset)==0);
 assert(presentContext.Object.FenceOutstanding==0);
 assert(c->CpuQueueCount==0 && c->Scheduler.QueuedFence==0 && c->DispatchedFence==0);
 assert(reset.LastAbortedFenceId==16 && released_backend==17 && renderContext.Object.FenceOutstanding==0);
 assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,19));c->RenderPacket.State=AdmissionRenderPacketQueued;
 c->RenderPacket.Description.Fence=19;platform_busy=1;finish_during_attempt=1;
 AdmissionDispatchQueuedWork(c);assert(render_launches==2 && c->DispatchedFence==19);
 c->PagingWorkersActive=1;c->PagingIdle=0;
 KeAcquireSpinLockAtDpcLevel(&c->PagingLock);AdmissionPagingUpdateIdleLocked(c);assert(!c->PagingIdle);
 c->PagingWorkersActive=0;AdmissionPagingUpdateIdleLocked(c);assert(c->PagingIdle);
 KeReleaseSpinLockFromDpcLevel(&c->PagingLock);
 assert(lock_depth==0);free(c);
 /* Physical retirement before the render notification must stay reserved,
  * even if preemption and an unrelated VSync DPC intervene. */
 c=calloc(1,sizeof(*c));assert(c);c->Started=c->InterfaceValid=c->SchedulerInitialized=1;c->PagingWorkItem=c;
 c->Interface.DeviceHandle=c;c->Interface.DxgkCbNotifyDpc=notify_dpc;
 c->Interface.DxgkCbSynchronizeExecution=synchronize;c->Interface.DxgkCbNotifyInterrupt=notify_interrupt;c->Interface.DxgkCbQueueDpc=queue_dpc;
 AppleAgxSchedulerInitialize(&c->Scheduler);AdmissionRenderPacketInitialize(&c->RenderPacket);
 assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,1));assert(AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,1));
 c->DispatchedFence=1;assert(AppleAgxSchedulerCompleteActiveFence(&c->Scheduler,0,0,1));
 preemption_notified=0;preempt.PreemptionFenceId=200;
 assert(AdmissionDdiPreemptCommand(c,&preempt)==0);assert(c->DispatchedFence==1 && !preemption_notified);
 c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);assert(c->DispatchedFence==1 && !preemption_notified);
 c->RenderDpcFence=1;c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);
 assert(preemption_notified==200 && preemption_completed==1 && c->DispatchedFence==0);
 a.SubmissionFenceId=2;assert(AdmissionPagingSubmitPresent(c,&a,b,4)==0);assert(c->Scheduler.ActiveFence==2);
 a.hContext=&presentContext;a.SubmissionFenceId=3;
 assert(AdmissionPagingSubmitPresent(c,&a,&gpuvaPresent,sizeof(gpuvaPresent))==0);
 assert(presentContext.Object.FenceOutstanding==3);
 a.SubmissionFenceId=4;
 assert(AdmissionPagingSubmitPresent(c,&a,&gpuvaPresent,sizeof(gpuvaPresent))==STATUS_DEVICE_BUSY);
 assert(AdmissionSchedulerRecordCompletion(c,2));c->PagingDpcPending=1;c->PagingCompletionStatus=0;
 RUN_PAGING_DPC(c);AdmissionDispatchQueuedWork(c);
 assert(c->PresentCopyContext==&presentContext && c->PagingFence==3);
 assert(AdmissionSchedulerRecordCompletion(c,3));c->PagingDpcPending=1;c->PagingCompletionStatus=0;
 RUN_PAGING_DPC(c);
 assert(presentContext.Object.FenceOutstanding==0 && c->PresentCopyContext==NULL);
 free(c);
 /* An already queued paging packet is resubmitted with its old fence. */
 c=calloc(1,sizeof(*c));assert(c);c->Started=c->SchedulerInitialized=1;
 c->PagingWorkItem=c;c->Interface.DeviceHandle=c;
 c->Interface.DxgkCbNotifyDpc=notify_dpc;
 c->InterfaceValid=1;c->Interface.DxgkCbSynchronizeExecution=synchronize;
 c->Interface.DxgkCbNotifyInterrupt=notify_interrupt;c->Interface.DxgkCbQueueDpc=queue_dpc;
 AppleAgxSchedulerInitialize(&c->Scheduler);
 unsigned char pagingRecord[sizeof(ADMISSION_PAGING_RECORD)]={0};
 a.hContext=NULL;a.Flags.Resubmission=0;a.SubmissionFenceId=20;
 c->PagingPending=1; /* Keep accepted packet in the software queue. */
 assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_PAGING,
                                pagingRecord,sizeof(pagingRecord))==STATUS_SUCCESS);
 assert(c->CpuQueueCount==1 && c->Scheduler.QueuedFence==20);
 c->PagingPending=0;preempt.PreemptionFenceId=30;
 assert(AdmissionDdiPreemptCommand(c,&preempt)==STATUS_SUCCESS);
 assert(c->CpuQueueCount==0 && c->Scheduler.PreemptedFenceCount==1);
 assert(c->Scheduler.PreemptionPhase==AppleAgxPreemptionIdle);
 a.Flags.Resubmission=1;c->PagingPending=1;
 assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_PAGING,
                                pagingRecord,sizeof(pagingRecord))==STATUS_SUCCESS);
 assert(c->CpuQueueCount==1 && c->Scheduler.QueuedFence==20 &&
        c->Scheduler.PreemptedFenceCount==0);
 free(c);
 /* A GDI submission is accepted whatever the scheduler does (a refusal is
  * bugcheck 0x119/2), its job runs once and in order, and a job Windows will
  * repeat is not kept here as well. */
 {
  static ADMISSION_GDI_SUBMISSION job;
  c=calloc(1,sizeof(*c));assert(c);c->Started=c->SchedulerInitialized=1;
  c->PagingWorkItem=c;c->Interface.DeviceHandle=c;c->Interface.DxgkCbNotifyDpc=notify_dpc;
  AppleAgxSchedulerInitialize(&c->Scheduler);
  c->InterfaceValid=1;c->Interface.DxgkCbSynchronizeExecution=synchronize;
  c->Interface.DxgkCbNotifyInterrupt=notify_interrupt;c->Interface.DxgkCbQueueDpc=queue_dpc;
  memset(&job,0x5a,sizeof(job));job.Job.OpCount=7;cpu_launches=0;
  a.hContext=NULL;a.Flags.Resubmission=0;
  assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,40));
  assert(AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,40));c->DispatchedFence=40;
  a.SubmissionFenceId=41;
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
  a.SubmissionFenceId=42;
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0);
  assert(cpu_launches==0 && c->CpuQueueCount==2);
  assert(AdmissionSchedulerRecordCompletion(c,40));AdmissionDispatchQueuedWork(c);
  assert(cpu_launches==1 && c->PagingFence==41 && c->GdiCpuBytes==sizeof(job) &&
         !memcmp(&c->GdiCpuJob,&job,sizeof(job)) && !c->PresentCopyBytes && !c->PagingRecordCount);
  assert(AdmissionSchedulerRecordCompletion(c,41));c->PagingDpcPending=1;RUN_PAGING_DPC(c);
  AdmissionDispatchQueuedWork(c);
  assert(cpu_launches==2 && c->PagingFence==42 && c->GdiCpuBytes==0); /* not drawn again */
  /* 42 runs: a preemption waits for it. The next job joins the preemption. */
  preempt.PreemptionFenceId=300;preemption_notified=0;
  assert(AdmissionDdiPreemptCommand(c,&preempt)==0 && !preemption_notified);
  a.SubmissionFenceId=43;a.Flags.Resubmission=1;
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
  assert(c->CpuQueueCount==0 && c->GdiJobs[AdmissionGdiJobDeferred]==1 &&
         c->Scheduler.PreemptedFenceCount==1 && c->Scheduler.LastSubmittedFence==43);
  assert(AdmissionSchedulerRecordCompletion(c,42));c->PagingDpcPending=1;RUN_PAGING_DPC(c);
  c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);
  assert(preemption_notified==300 && preemption_completed==42);
  a.SubmissionFenceId=44; /* repeated under a new fence */
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
  assert(cpu_launches==3 && c->PagingFence==44 && c->GdiCpuBytes==sizeof(job));
  assert(AdmissionSchedulerRecordCompletion(c,44));c->PagingDpcPending=1;RUN_PAGING_DPC(c);
  /* Stopped after a fault: held, and the reset of the engine ends it. */
  a.Flags.Resubmission=0;c->SchedulerFaulted=1;a.SubmissionFenceId=45;
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
  assert(cpu_launches==3 && c->CpuQueueCount==1 && c->Scheduler.QueuedFence==45);
  a.SubmissionFenceId=46;
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_NOP,NULL,0)==STATUS_DEVICE_BUSY);
  c->SchedulerFaulted=0;AdmissionDispatchQueuedWork(c);assert(c->PagingFence==45);
  assert(c->GdiJobs[AdmissionGdiJobLost]==0);
  /* No room: success, and the fence ends with the last accepted one. */
  for(a.SubmissionFenceId=46;c->CpuQueueCount<64;++a.SubmissionFenceId)
   assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0);
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
  assert(c->CpuQueueCount==64 && c->GdiJobs[AdmissionGdiJobLost]==1 &&
         c->GdiJobs[AdmissionGdiJobLostWhy]==ADMISSION_GDI_LOST_QUEUE &&
         c->Scheduler.LastSubmittedFence==a.SubmissionFenceId);
  /* ... and Windows is told, by its own fence, after the one before it. */
  {
   unsigned lost=a.SubmissionFenceId;unsigned f;
   assert(!interrupt_count && c->GdiLostFence==lost);
   for(f=45;;++f){
    assert(c->Scheduler.ActiveFence==f && !interrupt_count);
    assert(AdmissionSchedulerRecordCompletion(c,f));
    /* The end of f is known here, not yet to Windows. */
    AdmissionSchedulerDpc(c);assert(!interrupt_count);
    c->PagingDpcPending=1;RUN_PAGING_DPC(c);AdmissionSchedulerDpc(c);
    if(f+1u==lost) break;
   }
   assert(interrupt_count==1 && interrupts[0]==lost && dpcs_queued && !c->GdiLostFence);
   AdmissionSchedulerDpc(c);assert(interrupt_count==1);
   /* Nothing before it: at once. */
   c->PagingStopping=1;a.SubmissionFenceId=lost+1u;
   assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
   assert(interrupt_count==2 && interrupts[1]==lost+1u && c->Scheduler.CompletedFence==lost+1u);
   /* A render job before it whose end Windows has not heard of yet. */
   lost+=2u;c->PagingStopping=0;
   assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,lost) &&
          AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,lost));c->DispatchedFence=lost;
   c->PagingStopping=1;a.SubmissionFenceId=lost+1u;
   assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0);
   assert(AppleAgxSchedulerCompleteActiveFence(&c->Scheduler,0,0,lost));AdmissionSchedulerEndLostFence(c);
   assert(interrupt_count==2 && c->DispatchedFence==lost);
   c->RenderDpcFence=lost;c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);
   assert(!c->DispatchedFence && interrupt_count==3 && interrupts[2]==lost+1u);
   /* A preemption takes it along: not reported a second time. */
   c->PagingStopping=0;a.SubmissionFenceId=lost+2u;
   assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0);
   c->PagingStopping=1;a.SubmissionFenceId=lost+3u;
   assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0 && c->GdiLostFence==lost+3u);
   c->PagingStopping=0;preempt.PreemptionFenceId=301;assert(AdmissionDdiPreemptCommand(c,&preempt)==0);
   assert(AdmissionSchedulerRecordCompletion(c,lost+2u));c->PagingDpcPending=1;RUN_PAGING_DPC(c);
   AdmissionSchedulerDpc(c);AdmissionSchedulerDpc(c);
   assert(preemption_notified==301 && preemption_completed==lost+3u && interrupt_count==3);
   /* The report of a lost fence is out before anything later starts ... */
   lost+=4u;meanwhile=other_submits;meanwhile_fence=lost+1u;LOSE(lost);
   assert(interrupt_count==4 && interrupts[3]==lost && !c->GdiLostReporting && cpu_launches==launches_before);
   dpcs_queued=0;AdmissionSchedulerDpc(c);assert(cpu_launches==launches_before+1 && c->PagingFence==lost+1u);
   assert(AdmissionSchedulerRecordCompletion(c,lost+1u));c->PagingDpcPending=1;RUN_PAGING_DPC(c);
   /* ... or a preemption is reported, ... */
   lost+=2u;meanwhile=other_preempts;meanwhile_fence=302;LOSE(lost);
   assert(interrupt_count==5 && interrupts[4]==lost && !preemption_notified);
   AdmissionSchedulerDpc(c);assert(preemption_notified==302 && preemption_completed==lost && interrupt_count==5);
   AdmissionSchedulerDpc(c);
   /* ... or a second lost fence. */
   ++lost;meanwhile=other_loses;meanwhile_fence=lost+1u;LOSE(lost);
   assert(interrupt_count==6 && interrupts[5]==lost);
   AdmissionSchedulerDpc(c);++lost;assert(interrupt_count==7 && interrupts[6]==lost && !c->GdiLostFence);
   /* A reset in between ends the fence itself: no report after it. */
   ++lost;meanwhile=other_resets;meanwhile_fence=lost;LOSE(lost);
   assert(interrupt_count==7 && !c->GdiLostReporting && !c->GdiLostFence && !c->SchedulerFaulted);
   /* Lost while the preemption waits for the running job: its report
    * completes the fence, which gets none of its own after it. */
   ++lost;a.SubmissionFenceId=lost;
   assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,NULL,0)==0 && c->PagingFence==lost);
   preempt.PreemptionFenceId=303;preemption_notified=0;assert(AdmissionDdiPreemptCommand(c,&preempt)==0);
   ++lost;LOSE(lost);assert(c->GdiLostFence==lost && !preemption_notified);
   assert(AdmissionSchedulerRecordCompletion(c,lost-1u));c->PagingDpcPending=1;RUN_PAGING_DPC(c);
   AdmissionSchedulerDpc(c);AdmissionSchedulerDpc(c);
   assert(preemption_notified==303 && preemption_completed==lost && !c->GdiLostFence && interrupt_count==7);
   /* Lost while the preemption is being reported, its DPC over by then:
    * reported once the preemption is committed, without another DPC. */
   ++lost;meanwhile=other_loses;meanwhile_fence=lost;reports_before=interrupt_count;c->PagingStopping=1;
   preempt.PreemptionFenceId=304;assert(AdmissionDdiPreemptCommand(c,&preempt)==0);c->PagingStopping=0;
   assert(preemption_notified==304 && preemption_completed==lost-1u && interrupt_count==8 && interrupts[7]==lost);
   /* Lost behind the running job A, before a successor K that is already
    * kicked: K may end and be reported at any time, so nothing is sent for
    * the lost fence, and the report of K covers it. */
   {
    const unsigned A=++lost,K=A+2u;const ULONG sent=interrupt_count;
    assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,A) &&
           AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,A));c->DispatchedFence=A;
    LOSE(A+1u);assert(c->GdiLostFence==A+1u);
    assert(AppleAgxSchedulerQueueFence(&c->Scheduler,0,0,K) &&
           AppleAgxSchedulerKickQueuedFence(&c->Scheduler,0,0,K));
    assert(AppleAgxSchedulerCompleteActiveFence(&c->Scheduler,0,0,A) &&
           c->Scheduler.CompletedFence==A+1u);
    c->RenderDpcFence=A;c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);
    assert(!c->DispatchedFence && interrupt_count==sent && c->GdiLostFence==A+1u && !c->GdiLostReporting);
    assert(AppleAgxSchedulerActivateFence(&c->Scheduler,0,0,K));c->DispatchedFence=K;
    assert(AppleAgxSchedulerCompleteActiveFence(&c->Scheduler,0,0,K));
    c->RenderDpcFence=K;c->SchedulerDpcPending=1;AdmissionSchedulerDpc(c);
    assert(interrupt_count==sent && !c->GdiLostFence && !c->SchedulerFaulted);
    lost=K;
   }
   /* The context of a job stays held while the job waits or is drawn. */
   {
    int running,waiting;
    job.ContextToken=(uintptr_t)&running;assert(!AdmissionGdiCpuHoldsContext(c,&running));
    a.SubmissionFenceId=++lost;assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
    job.ContextToken=(uintptr_t)&waiting;
    a.SubmissionFenceId=++lost;assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,sizeof(job))==0);
    assert(c->CpuQueueCount==1 && AdmissionGdiCpuHoldsContext(c,&running) &&
           AdmissionGdiCpuHoldsContext(c,&waiting) && !AdmissionGdiCpuHoldsContext(c,c));
    c->GdiCpuBytes=0; /* the worker, drawn */
    assert(!AdmissionGdiCpuHoldsContext(c,&running) && AdmissionGdiCpuHoldsContext(c,&waiting));
   }
  }
  /* Not a job: the caller's mistake is still seen. */
  assert(AdmissionCpuQueueSubmit(c,&a,ADMISSION_CPU_PACKET_GDI,&job,8)==STATUS_INVALID_PARAMETER);
  assert(lock_depth==0);free(c);
 }
 return 0;
}
'''
        queue=(RENDER/'src/work_queue_windows.c').read_text().replace('#include "render_admission.h"','')
        reset_helper=re.search(r'static __declspec\(noinline\) NTSTATUS AdmissionResetEngineInternal\(.*?^}',scheduler,re.S|re.M).group(0)
        lost_helper=re.search(r'typedef struct _ADMISSION_LOST_FENCE_NOTIFICATION.*?(?=_Use_decl_annotations_ VOID AdmissionSchedulerDpc)',scheduler,re.S).group(0)
        release_helper=re.search(r'static VOID AdmissionCpuQueueReleaseContextsLocked\(.*?^}',scheduler,re.S|re.M).group(0)
        notify_helper=re.search(r'typedef struct _ADMISSION_PREEMPTION_NOTIFICATION.*?} ADMISSION_PREEMPTION_NOTIFICATION;',scheduler,re.S).group(0)+''.join(
            '\n'+re.search(r'static BOOLEAN '+n+r'\(.*?^}',scheduler,re.S|re.M).group(0)+'\n' for n in
            ('AdmissionNotifyPreemptionAtInterrupt','AdmissionSchedulerTryNotifyPreemption'))
        body=(shim+notify_helper+function(scheduler,'AdmissionSchedulerRecordCompletion')+
              function(scheduler,'AdmissionSchedulerSubmitFence')+queue+
              function(paging,'AdmissionPagingSubmitPresent')+
              function(paging,'AdmissionPagingUpdateIdleLocked')+
              function(paging,'AdmissionPagingDpc')+release_helper+
              function(scheduler,'AdmissionDdiPreemptCommand')+
              lost_helper+function(scheduler,'AdmissionSchedulerDpc')+
              reset_helper+entry+function(scheduler,'AdmissionDdiResetEngine')+cases)
        with tempfile.TemporaryDirectory() as tmp:
            program=Path(tmp)/'queue.c';program.write_text(body);binary=Path(tmp)/'queue'
            subprocess.run([os.environ.get('CC','clang'),'-std=c11','-Wall','-Wextra','-Werror',
                            '-fsanitize=address,undefined','-I',str(RENDER/'include'),'-I',str(SHARED/'include'),
                            str(program),str(SHARED/'src/apple_agx_scheduler.c'),
                            str(RENDER/'src/render_submission.c'),'-o',str(binary)],check=True)
            subprocess.run([str(binary)],check=True)
