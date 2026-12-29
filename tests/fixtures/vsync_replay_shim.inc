
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "apple_agx_fixed_panel.h"
#include "apple_agx_vsync.h"
#include "apple_agx_display_power.h"
#include <assert.h>
#include <limits.h>
typedef unsigned long long ULONGLONG;typedef long long LONGLONG;typedef unsigned ULONG;typedef void*PVOID;typedef void*HANDLE;typedef unsigned KIRQL;typedef int KSPIN_LOCK;
typedef struct{long long QuadPart;}LARGE_INTEGER;
typedef struct{int Armed;long Period;}KTIMER;
typedef struct{int Queued;}KDPC;
/* Work items: queued here, run by run_work() at PASSIVE_LEVEL (a hung Windows never calls it). */
typedef struct{int Set;}KEVENT;typedef void*PDEVICE_OBJECT;typedef struct{int Allocated;void(*Routine)(PDEVICE_OBJECT,void*);void*Context;}IO_WORKITEM,*PIO_WORKITEM;
#define NotificationEvent 0
#define IO_NO_INCREMENT 0
#define CriticalWorkQueue 0
#define Executive 0
#define KeInitializeEvent(e,k,s) ((e)->Set=(s))
#define KeClearEvent(e) ((e)->Set=0)
#define KeSetEvent(e,i,w) ((e)->Set=1)
static IO_WORKITEM fake_work;
static void run_work(void){void(*f)(PDEVICE_OBJECT,void*)=fake_work.Routine;fake_work.Routine=0;if(f)f(0,fake_work.Context);}
static PIO_WORKITEM IoAllocateWorkItem(PDEVICE_OBJECT d){(void)d;assert(!fake_work.Allocated);fake_work=(IO_WORKITEM){1,0,0};return &fake_work;}
static void IoFreeWorkItem(PIO_WORKITEM w){assert(w->Allocated&&!w->Routine);w->Allocated=0;}
static void IoQueueWorkItem(PIO_WORKITEM w,void(*f)(PDEVICE_OBJECT,void*),int q,void*c){(void)q;assert(w->Allocated&&!w->Routine);w->Routine=f;w->Context=c;}
/* An event is waited for by running the worker. */
typedef int KMUTEX;
static int wait_mutex(KMUTEX*m){assert(!*m);*m=1;return 0;}
static int wait_event(KEVENT*e){if(!e->Set)run_work();assert(e->Set);return 0;}
#define KeWaitForSingleObject(o,r,k,a,t) _Generic((o),KMUTEX*:wait_mutex,KEVENT*:wait_event)(o)
static ULONGLONG fakeNow;static unsigned fakeIrql;static unsigned freed,flushed,timer_sets;
#define PASSIVE_LEVEL 0
#define MAXLONGLONG LLONG_MAX
#define ADMISSION_SCANOUT_TAG 1
#define ADMISSION_SCANOUT_TIMEOUT_MS 2000ULL
#define STATUS_DEVICE_BUSY -3
#define STATUS_INVALID_PARAMETER -4
#define STATUS_INVALID_DEVICE_STATE -7
#define STATUS_UNSUCCESSFUL -5
#define STATUS_DEVICE_HARDWARE_ERROR -6
#define NT_SUCCESS(x) ((x)>=0)
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define RtlCopyMemory(p,s,n) memcpy(p,s,n)
static ULONGLONG KeQueryInterruptTimePrecise(void*p){assert(p);*(ULONGLONG*)p=fakeNow;return fakeNow;}
static unsigned KeGetCurrentIrql(void){return fakeIrql;}
static void KeAcquireSpinLock(KSPIN_LOCK*p,KIRQL*o){(void)p;*o=fakeIrql;fakeIrql=2;}
static void KeReleaseSpinLock(KSPIN_LOCK*p,KIRQL o){(void)p;fakeIrql=o;}
static int KeSetTimer(KTIMER*t,LARGE_INTEGER d,KDPC*p){(void)d;(void)p;assert(fakeIrql<=2);t->Armed=1;timer_sets++;return 1;}
static int KeCancelTimer(KTIMER*t){t->Armed=0;return 1;}
/* Display power: the lease timer, PASSIVE waits (delay_hook = what happens meanwhile) and the start switch. */
#define DISPATCH_LEVEL 2
#define KernelMode 0
static unsigned lease_sets,switch_value;static void(*delay_hook)(void);
static int KeSetTimerEx(KTIMER*t,LARGE_INTEGER d,long period,KDPC*p){(void)d;(void)p;assert(fakeIrql<=2&&period>0);t->Armed=1;t->Period=period;lease_sets++;return 1;}
static void KeInitializeTimer(KTIMER*t){t->Armed=0;}
#define KeInitializeDpc(d,r,c) ((void)(r),(void)(c),(d)->Queued=0)
static ULONGLONG clock_tick; /* nonzero: a sleep ends on the next clock tick */
static int KeDelayExecutionThread(int m,int a,LARGE_INTEGER*i){(void)m;(void)a;assert(fakeIrql==0&&i->QuadPart<0);fakeNow+=(ULONGLONG)-i->QuadPart;if(clock_tick)fakeNow=(fakeNow+clock_tick-1)/clock_tick*clock_tick;if(delay_hook)delay_hook();return 0;}
static void KeRaiseIrql(KIRQL n,KIRQL*o){*o=fakeIrql;assert(n>=fakeIrql);fakeIrql=n;}
static void KeLowerIrql(KIRQL o){fakeIrql=o;}
#define AdmissionScanoutSwitchValue(c,n,d) ((void)(c),(void)sizeof(n),(void)(d),switch_value)
static int KeRemoveQueueDpc(KDPC*d){d->Queued=0;return 1;}
static void KeFlushQueuedDpcs(void){flushed=1;}
static void ExFreePoolWithTag(void*p,unsigned tag){(void)p;(void)tag;assert(flushed);freed=1;}
/* EXP1091: AdmissionScanoutQueryTimeline snapshots into nonpaged pool; no scenario queries. */
#define POOL_FLAG_NON_PAGED 0x40ULL
#define STATUS_INSUFFICIENT_RESOURCES -8
static void*ExAllocatePool2(ULONGLONG f,unsigned long n,unsigned tag){(void)f;(void)n;(void)tag;assert(!"unexpected allocation");return NULL;}
typedef int32_t LONG; typedef int64_t LONG64; typedef int BOOLEAN; typedef int NTSTATUS; typedef void VOID;
#define TRUE 1
#define FALSE 0
#define STATUS_DEVICE_NOT_READY -1
#define STATUS_SUCCESS 0
#define _Use_decl_annotations_
#define DXGK_INTERRUPT_CRTC_VSYNC 1
#define DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2 10
typedef struct {unsigned LayerIndex;unsigned long long PresentId;struct{unsigned Value;}Flags;} DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2;
#define RtlZeroMemory(p,n) memset(p,0,n)
/* What a tick or an interrupt does between two unsynchronized steps. */
static unsigned fakeIrql;static void(*between)(void);
static LONG InterlockedCompareExchange(volatile LONG*p,LONG v,LONG c){if(between&&fakeIrql<3){void(*h)(void)=between;between=0;h();}LONG o=*p;if(o==c)*p=v;return o;}
static LONG64 InterlockedCompareExchange64(volatile LONG64*p,LONG64 v,LONG64 c){LONG64 o=*p;if(o==c)*p=v;return o;}
static LONG InterlockedExchange(volatile LONG*p,LONG v){LONG o=*p;*p=v;return o;}
static LONG64 InterlockedExchange64(volatile LONG64*p,LONG64 v){LONG64 o=*p;*p=v;return o;}
static LONG InterlockedIncrement(volatile LONG*p){return ++*p;}
#define ADMISSION_MPO_GATE_CLEAR_STOP 1u /* S2-1b receipt (render_admission.h) */
typedef struct {int InterruptType;struct{unsigned VidPnTargetId;struct{LONG64 QuadPart;} PhysicalAddress;}CrtcVsync;struct{unsigned VidPnTargetId,PhysicalAdapterMask,MultiPlaneOverlayVsyncInfoCount;DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2*pMultiPlaneOverlayVsyncInfo;unsigned long long GpuFrequency,GpuClockCounter;}CrtcVsyncWithMultiPlaneOverlay2;} DXGKARGCB_NOTIFY_INTERRUPT_DATA;
/*DISPLAY_POWER_TYPES*/
/* The hidden source (EXP3273): real code; identity types as render_admission.h. */
#define ADMISSION_SCANOUT_BLACK_WAIT_MS 100u
static ULONGLONG AdmissionScanoutTime100ns(void);
typedef unsigned long long APPLE_AGX_U64;
typedef struct { ULONG Count; ULONG LayerIndex[2]; ULONGLONG PresentId[2]; } ADMISSION_MPO_COMPLETION;
typedef struct { volatile LONG BlackSwaps, BlackLatches, BlackFailures, BlackTimeouts, HiddenFlips, HiddenBusy, HeldShown, HeldFailures, HeldDropped, ShowDelayMs, ShowCalls, ForcedShows, LateShowCalls, LastShowWaitMs; } HIDDEN_COUNTS;
typedef struct {int SourceVisible;PDEVICE_OBJECT PhysicalDeviceObject;ADMISSION_DISPLAY_POWER DisplayPower;void*ScanoutRuntime;int InterfaceValid;struct{void*DeviceHandle;void(*DxgkCbNotifyInterrupt)(void*,DXGKARGCB_NOTIFY_INTERRUPT_DATA*);int(*DxgkCbQueueDpc)(void*);void(*DxgkCbNotifyDpc)(void*);NTSTATUS(*DxgkCbSynchronizeExecution)(void*,BOOLEAN(*)(void*),void*,ULONG,BOOLEAN*);}Interface;volatile LONG LastInterruptStatus,InterruptCount,InterruptAckCount,SchedulerDpcPending,RenderDpcFence,DpcCount,SchedulerInitialized,SchedulerFaulted;KSPIN_LOCK SchedulerLock;struct{ULONG CompletedFence,LastSubmittedFence,LastAbortedFence;}Scheduler,PagingScheduler;ULONG LiveAdditivePaging;volatile LONG PagingAdapterResetting;struct{int HaltObserve;}GpuReset;struct{volatile LONG Slot1Retires,TwoPlaneLatches,RemovalLatches,HoldDropped,ReportedIds0,ReportedIds1,SwapFailures,SwapRetries,SwapRetryLatched,SwapRetryExhaustedReported,LastSwapFailureResult,ForeignErrors,Busy,NotVisible,S3BusyNotVisible,S3BusyNoRuntime,S3BusyBrokerRejected,S3BusyNotQualified,S3BusyTransport,TransportFailures,LastTransportResult,LastBrokerRefusal,LastRefusalCount,BrokerRefusals;APPLE_AGX_SCANOUT_LAYER LastRefusalRecords[2];}Mpo;struct{ULONG Valid;}MpoHold;volatile LONG MpoHoldLock;struct{volatile LONG EffectiveTransitions,LastEffectiveClearReason;}MpoGate;struct{ULONG Valid,Enabled;HANDLE hAllocation;}MpoPlanes[2];HIDDEN_COUNTS HiddenSource;volatile LONG64 MpoPublishTime100ns;struct{volatile LONG Owed;}Brightness;int DisplayActive;ULONG CommittedWidth,CommittedHeight,CommittedStride;struct{volatile LONG LastSourceAddressFormat,LastSourceAddressWidth,LastSourceAddressHeight,LayoutRefusals,GeometryRefusals,FormatRefusals,DeferredFlips;}DisplayModes;struct{struct{struct{ULONGLONG Base;}Local;}Topology;}Memory;} ADMISSION_CONTEXT;
static unsigned notifications,dpcs,notified_dpcs;static LONG64 last_address;static int last_type;static unsigned long long last_present_id;
/* S2: every VSYNC_INFO2 entry of the last MPO notification. */
static unsigned last_mpo_count,last_mpo_layer[2];static unsigned long long last_mpo_id[2];
static void notify(void*c,DXGKARGCB_NOTIFY_INTERRUPT_DATA*d){(void)c;notifications++;last_type=d->InterruptType;if(d->InterruptType==DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2){unsigned k;last_mpo_count=d->CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount;assert(last_mpo_count>=1&&last_mpo_count<=2);for(k=0;k<last_mpo_count;++k){last_mpo_layer[k]=d->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo[k].LayerIndex;last_mpo_id[k]=d->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo[k].PresentId;}last_present_id=last_mpo_id[0];}else last_address=d->CrtcVsync.PhysicalAddress.QuadPart;}
static void notify_dpc(void*c){(void)c;notified_dpcs++;}
static int queue(void*c){(void)c;dpcs++;return 1;}
static unsigned irq;static APPLE_AGX_SCANOUT_U64 latch;
static APPLE_AGX_SCANOUT_BOOL read32(void*c,unsigned o,unsigned*v){(void)c;if(o!=APPLE_AGX_SCANOUT_MMIO_OFFSET+APPLE_AGX_SCANOUT_REG_IRQ_STATUS)return 0;*v=irq;return 1;}
static APPLE_AGX_SCANOUT_BOOL read64(void*c,unsigned o,APPLE_AGX_SCANOUT_U64*v){(void)c;if(o!=APPLE_AGX_SCANOUT_MMIO_OFFSET+APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE)return 0;*v=latch;return 1;}
static APPLE_AGX_SCANOUT_BOOL write32(void*c,unsigned o,unsigned v){(void)c;if(o==APPLE_AGX_SCANOUT_MMIO_OFFSET+APPLE_AGX_SCANOUT_REG_IRQ_ENABLE)return 1;if(o!=APPLE_AGX_SCANOUT_MMIO_OFFSET+APPLE_AGX_SCANOUT_REG_IRQ_STATUS)return 0;irq&=~v;return 1;}

static NTSTATUS sync_exec(void*d,BOOLEAN(*f)(void*),void*c,ULONG n,BOOLEAN*out){unsigned o=fakeIrql;(void)d;(void)n;fakeIrql=3;*out=f(c);fakeIrql=o;return 0;}

static void AdmissionBugcheckDisplayMap(ADMISSION_CONTEXT *c) { (void)c; }
static void AdmissionBugcheckDisplayUnmap(ADMISSION_CONTEXT *c) { (void)c; }
static VOID AdmissionDisplayPowerRenew(ADMISSION_CONTEXT *Context);
static VOID AdmissionDisplayPowerWake(ADMISSION_CONTEXT *Context);
static ADMISSION_SCANOUT_RUNTIME *AdmissionScanoutGet(ADMISSION_CONTEXT*c){return c?c->ScanoutRuntime:0;}
static void setup(ADMISSION_CONTEXT*c,ADMISSION_SCANOUT_RUNTIME*r){memset(c,0,sizeof(*c));memset(r,0,sizeof(*r));c->ScanoutRuntime=r;c->InterfaceValid=1;c->Interface.DxgkCbSynchronizeExecution=sync_exec;c->Interface.DxgkCbNotifyDpc=notify_dpc;r->Panel.Visible=1;r->Timeline.Running=1;r->Timeline.Enabled=1;r->VsyncNotifyEnabled=1;fakeNow=10000000;fakeIrql=0;freed=flushed=timer_sets=0;c->Interface.DxgkCbNotifyInterrupt=notify;c->Interface.DxgkCbQueueDpc=queue;r->Adapter=c;r->IrqEnabled=1;r->Panel.Started=1;r->Panel.Scanout.Qualified=1;r->Panel.Scanout.AbiVersion=2;r->Panel.Scanout.Capabilities=APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES;r->Panel.Scanout.Io.Read32=read32;r->Panel.Scanout.Io.Read64=read64;r->Panel.Scanout.Io.Write32=write32;notifications=dpcs=0;last_address=0;irq=0;}
static void pending(ADMISSION_SCANOUT_RUNTIME*r,unsigned seq,LONG64 address){r->PendingValid=1;r->PresentGate=1;r->PendingSequence=seq;r->PendingPhysicalAddress=address;r->Panel.Scanout.PresentPending=1;r->Panel.Scanout.PendingPresentSequence=seq;irq=APPLE_AGX_SCANOUT_IRQ_LATCHED;latch=seq;}

static BOOLEAN AdmissionScanoutPrimaryRecord(ADMISSION_CONTEXT*c,APPLE_AGX_SCANOUT_LAYER*l); /* real or NO_PLANES */
static unsigned publishes_due; /* receipts.c: at most one a second */
static void AdmissionQueueMpoPublish(ADMISSION_CONTEXT*c){if(!c->MpoPublishTime100ns)++publishes_due;}
static APPLE_AGX_SCANOUT_U64 AdmissionScanoutNow(void*p){(void)p;return fakeNow/10000;}

static void AdmissionPagingDpc(ADMISSION_CONTEXT*c){(void)c;}
static VOID AdmissionPlatformMailboxDpc(ADMISSION_CONTEXT *Context) { (void)Context; } /* IRQ-completion step 2 */
static VOID AdmissionMpoPublishStop(ADMISSION_CONTEXT *Context) { (void)Context; } /* NP-1: receipt work item (receipts.c) */
/* HOLD-1/2 (mpo_windows.c); the replay holds no set: the ISR commits through AdmissionMpoCommitPendingSource. */
/* HOLD-2 (mpo_windows.c / render_admission.h): commit sources and the timing ring. */
#define ADMISSION_MPO_TIMING_COMMIT_LATCH 5u
#define ADMISSION_MPO_TIMING_COMMIT_TICK 6u
#define ADMISSION_MPO_TIMING_LATCH 7u
static unsigned commit_latch_calls, commit_tick_calls, timing_latches;
/* HOLD-3b: the ISR hands a held set to the commit DPC; it never commits. */
static VOID AdmissionMpoQueueCommit(ADMISSION_CONTEXT *Context, BOOLEAN Latch) { (void)Context; if (Latch) ++commit_latch_calls; else ++commit_tick_calls; }
static unsigned notify_notes;
static VOID AdmissionMpoNoteNotify(ADMISSION_CONTEXT *Context) { (void)Context; ++notify_notes; }
static ULONG timing_kind, timing_mask; static ULONGLONG timing_id;
#define ADMISSION_MPO_TIMING_REPORT_UNSCANNED 9u
static VOID AdmissionMpoTimingRecord(ADMISSION_CONTEXT *Context, ULONG Kind, ULONG Mask, ULONGLONG Id) { (void)Context; timing_kind = Kind; timing_mask = Mask; timing_id = Id; if (Kind == ADMISSION_MPO_TIMING_LATCH) ++timing_latches; }
static VOID AdmissionMpoCommitDpcStop(ADMISSION_CONTEXT *Context) { (void)Context; }
static unsigned vsync_notes, latch_notes; /* HOLD-3 */
static VOID AdmissionMpoNoteLatch(ADMISSION_CONTEXT *Context) { (void)Context; ++vsync_notes; ++latch_notes; }
static VOID AdmissionMpoNoteTick(ADMISSION_CONTEXT *Context) { (void)Context; ++vsync_notes; }
static VOID AdmissionMpoHoldClear(void *Hold) { (void)Hold; } /* HOLD-1 (mpo_hold.c) */
static void AdmissionSchedulerDpc(ADMISSION_CONTEXT*c){(void)c;}
/* C1: brightness interface (brightness_windows.c); counted for the replay. */
#define ADMISSION_BRIGHTNESS_SWAP_NONE 0u
#define ADMISSION_BRIGHTNESS_SWAP_LATCHED 1u
#define ADMISSION_BRIGHTNESS_SWAP_FAILED 2u
static unsigned brightness_stops,brightness_dpcs;
static void AdmissionBrightnessStop(ADMISSION_CONTEXT*c){(void)c;++brightness_stops;}
static void AdmissionBrightnessDpc(ADMISSION_CONTEXT*c){(void)c;++brightness_dpcs;}
/* Colour matrix measurement: a receipt before the RELEASE, no scan-out state. */
#define AdmissionScanoutColorTestRecord(Context,Runtime) ((void)(Context),(void)(Runtime))
static void AdmissionRenderCorrelationDpcWindows(ADMISSION_CONTEXT*c,ULONG f,ULONGLONG t){(void)c;(void)f;(void)t;}
static ULONGLONG KeQueryInterruptTime(void){return fakeNow;}

typedef struct {ULONG NodeOrdinal,EngineOrdinal,LastAbortedFenceId;} DXGKARG_RESETENGINE;
static NTSTATUS reset_status;
static NTSTATUS AdmissionDdiResetEngine(HANDLE c,DXGKARG_RESETENGINE*a){(void)a;ADMISSION_SCANOUT_RUNTIME*r=((ADMISSION_CONTEXT*)c)->ScanoutRuntime;assert(!r->Timeline.Running&&!r->VsyncTimer.Armed&&flushed);return reset_status;}
#define ADMISSION_GPU_RESET_ADAPTER 2u
static NTSTATUS AdmissionResetEngineEntry(HANDLE c,DXGKARG_RESETENGINE*a,ULONG e){(void)e;return AdmissionDdiResetEngine(c,a);}
static void AdmissionPlatformRuntimeTdrHaltObserve(ADMISSION_CONTEXT*c,int*o){(void)c;(void)o;} /* TDR-H0, switch off */
/* Run for real in test_paging_reset_discard.py. */
static void AdmissionPagingDiscardUnsubmitted(ADMISSION_CONTEXT*c,BOOLEAN restart){(void)c;(void)restart;}
static void AdmissionRecordPagingDiscard(ADMISSION_CONTEXT*c){(void)c;}
