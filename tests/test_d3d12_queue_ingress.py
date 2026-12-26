"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

C84: the runtime holds only the queue's own kernel context for
ID3D12CommandQueue::Wait, while the driver submits on its owner context, so a
consumer could read a shared texture before the producer had written it. The
bridge of agx_d3d12_ddi.cpp runs here as compiled into the driver, over a model
of the kernel in which every context is its own timeline of waits, signals and
work. Checked: work never starts before a wait its queue took, nor completes
after the application's own fence; a producer on the same owner context may
come after the consumer without a deadlock; order in a queue; a list may be
Reset at once; a wait that never ends does not hang the queue's destruction;
nothing at all happens in a process that opened no foreign texture. A tile
mapping update stays behind the queue's deferred Executes; work dropped with
its queue never lets the application's fence pass; the worker never enters the
runtime's error callback, whose lock the thread destroying the queue may hold.
A replay that fails does not let the queue pass work still on the GPU. A device
removed while an entry is replayed does not free that entry twice. Before the
first wait of a queue for its worker the owner is told, without its lock held by
the caller, so that no CPU lock waits for the whole device.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from tests import d3d12_heap_ranges_source as heap_ranges

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
DDI = D3D12 / 'agx_d3d12_ddi.cpp'

SHIM = r'''
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>
using UINT=unsigned; using UINT64=uint64_t; using SIZE_T=size_t; using LONG=int; using LONGLONG=int64_t; using DWORD=unsigned;
using HANDLE=void*; using D3DKMT_HANDLE=unsigned; using HRESULT=int32_t; using BOOL=int; using LPVOID=void*;
#define WINAPI
#define TRUE 1
#define FALSE 0
#define INFINITE 0xffffffffu
#define WAIT_OBJECT_0 0u
#define WAIT_TIMEOUT 258u
#define WAIT_FAILED 0xffffffffu
#define HEAP_ZERO_MEMORY 8u
#define FAILED(h) ((h)<0)
#define SUCCEEDED(h) ((h)>=0)
#define HRESULT_FROM_WIN32(e) E_FAIL
constexpr HRESULT S_OK=0,S_FALSE=1,E_FAIL=(HRESULT)0x80004005,E_INVALIDARG=(HRESULT)0x80070057,E_OUTOFMEMORY=(HRESULT)0x8007000E,
 E_NOINTERFACE=(HRESULT)0x80004002,DXGI_ERROR_DEVICE_REMOVED=(HRESULT)0x887A0005,DXGI_ERROR_DEVICE_HUNG=(HRESULT)0x887A0006,DXGI_ERROR_DEVICE_RESET=(HRESULT)0x887A0007;
static std::mutex big; static std::condition_variable changed;   /* one lock for events and the kernel model */
static int live; static std::mutex live_lock;
static void *GetProcessHeap(){return nullptr;}
static void *HeapAlloc(void*,unsigned,size_t n){std::lock_guard<std::mutex> l(live_lock);++live;return calloc(1,n);}
static void *HeapReAlloc(void*,UINT,void*p,SIZE_T n){return realloc(p,n);}
static void HeapFree(void*,unsigned,void*p){std::lock_guard<std::mutex> l(live_lock);assert(p);--live;free(p);}
struct SRWLOCK{void*p;}; static std::map<SRWLOCK*,std::mutex> locks; static std::mutex locks_lock;
static std::mutex &of(SRWLOCK*s){std::lock_guard<std::mutex> l(locks_lock);return locks[s];}
static void InitializeSRWLock(SRWLOCK*){} static void AcquireSRWLockExclusive(SRWLOCK*s){of(s).lock();} static void ReleaseSRWLockExclusive(SRWLOCK*s){of(s).unlock();} static void AcquireSRWLockShared(SRWLOCK*s){of(s).lock();} static void ReleaseSRWLockShared(SRWLOCK*s){of(s).unlock();}
struct CONDITION_VARIABLE{void*p;}; static std::map<CONDITION_VARIABLE*,std::condition_variable_any> leaves;
static std::condition_variable_any &of(CONDITION_VARIABLE*c){std::lock_guard<std::mutex> l(locks_lock);return leaves[c];}
static void InitializeConditionVariable(CONDITION_VARIABLE*){} static void WakeAllConditionVariable(CONDITION_VARIABLE*c){of(c).notify_all();}
static BOOL SleepConditionVariableSRW(CONDITION_VARIABLE*c,SRWLOCK*s,DWORD ms,unsigned){if(ms==INFINITE){of(c).wait(of(s));return TRUE;}return of(c).wait_for(of(s),std::chrono::milliseconds(ms))==std::cv_status::no_timeout;}
struct Object{bool manual,set;std::thread *thread;};
static HANDLE CreateEventW(void*,BOOL manual,BOOL set,void*){{std::lock_guard<std::mutex> l(live_lock);++live;}return new Object{manual!=0,set!=0,nullptr};}
static void SetEvent(HANDLE h){std::lock_guard<std::mutex> l(big);((Object*)h)->set=true;changed.notify_all();}
static DWORD WaitForMultipleObjects(DWORD n,const HANDLE*h,BOOL,DWORD ms){
 std::unique_lock<std::mutex> l(big);const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(ms==INFINITE?0:ms);
 for(;;){for(DWORD i=0;i<n;++i){auto*o=(Object*)h[i];if(o->set){if(!o->manual)o->set=false;return i;}}
  if(ms==INFINITE)changed.wait(l);else if(std::chrono::steady_clock::now()>=end)return WAIT_TIMEOUT;else changed.wait_until(l,end);}
}
static DWORD WaitForSingleObject(HANDLE h,DWORD ms){return WaitForMultipleObjects(1,&h,FALSE,ms);}
static bool unborn; static std::atomic<Object*> killed{nullptr}; /* a thread the loader lock holds back; one the end of the process killed */
static HANDLE CreateThread(void*,size_t,DWORD(*f)(void*),void*c,DWORD,DWORD*){auto*o=(Object*)CreateEventW(nullptr,1,0,nullptr);if(unborn)return o;o->thread=new std::thread([=]{f(c);SetEvent(o);});return o;}
typedef void*HMODULE;typedef const wchar_t*LPCWSTR;
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4
static std::atomic<int> modules;static BOOL GetModuleHandleExW(DWORD,LPCWSTR,HMODULE*m){++modules;*m=&modules;return TRUE;}
static BOOL FreeLibrary(HMODULE){--modules;return TRUE;}
#define FreeLibraryAndExitThread(m,code) do{FreeLibrary(m);return code;}while(0) /* the last statement of the thread */
static void forget(Object*); /* the kernel keeps its own reference to an event */
static void CloseHandle(HANDLE h){auto*o=(Object*)h;if(o==killed)return;forget(o);if(o->thread){o->thread->join();delete o->thread;}delete o;std::lock_guard<std::mutex> l(live_lock);--live;}
static void Sleep(DWORD ms){std::this_thread::sleep_for(std::chrono::milliseconds(ms));}
static DWORD GetLastError(){return 0;}
union LARGE_INTEGER{int64_t QuadPart;};
static void QueryPerformanceFrequency(LARGE_INTEGER*v){v->QuadPart=1000000;}
static void QueryPerformanceCounter(LARGE_INTEGER*v){v->QuadPart=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();}
static DWORD GetEnvironmentVariableA(const char*n,char*o,DWORD size){const char*v=getenv(n);if(!v)return 0;if(strlen(v)>=size)return strlen(v)+1;strcpy(o,v);return strlen(v);}
static std::mutex log_lock; static std::map<std::string,int> receipts;
static void AdmissionUmdDiagnostic(const char*s,HRESULT,const UINT*,UINT){std::lock_guard<std::mutex> l(log_lock);++receipts[s];}
static int got(const char*s){std::lock_guard<std::mutex> l(log_lock);return receipts[s];}

/* the kernel: every context runs its packets in order, alone */
struct Packet{int kind;D3DKMT_HANDLE fence;UINT64 value;int work;};  /* 0 wait, 1 signal, 2 work */
static std::map<HANDLE,std::deque<Packet>> contexts; static std::map<D3DKMT_HANDLE,UINT64*> fences;
struct Waiter{D3DKMT_HANDLE fence;UINT64 value;Object*event;}; static std::vector<Waiter> waiters;
static void forget(Object*o){std::lock_guard<std::mutex> l(big);for(auto w=waiters.begin();w!=waiters.end();)w=w->event==o?waiters.erase(w):w+1;}
static DWORD GetCurrentThreadId(){static std::atomic<DWORD> last{0};static thread_local DWORD id=++last;return id;}
static std::vector<int> gpu; static bool gpu_busy; static uintptr_t names=100;
static void run_locked(){
 for(bool again=true;again;){again=false;
  for(auto&c:contexts)while(!c.second.empty()){auto p=c.second.front();
   if(p.kind==0&&*fences[p.fence]<p.value)break;
   if(p.kind==2&&gpu_busy)break;
   if(p.kind==1&&*fences[p.fence]!=~0ull)*fences[p.fence]=p.value; /* written as it stands, also backwards; a removed device's stay */
   if(p.kind==2)gpu.push_back(p.work);
   c.second.pop_front();again=true;}}
 for(auto w=waiters.begin();w!=waiters.end();)if(*fences[w->fence]>=w->value){w->event->set=true;w=waiters.erase(w);}else ++w;
 changed.notify_all();}
static void put(HANDLE c,Packet p){std::lock_guard<std::mutex> l(big);assert(contexts.count(c));contexts[c].push_back(p);run_locked();}
static D3DKMT_HANDLE fence_new(){std::lock_guard<std::mutex> l(big);auto f=(D3DKMT_HANDLE)++names;fences[f]=new UINT64(0);return f;}
static void cpu_signal(D3DKMT_HANDLE f,UINT64 v){std::lock_guard<std::mutex> l(big);if(*fences[f]<v)*fences[f]=v;run_locked();}
static UINT64 reached(D3DKMT_HANDLE f){std::lock_guard<std::mutex> l(big);return *fences[f];}
static HANDLE context_new(){std::lock_guard<std::mutex> l(big);HANDLE c=(HANDLE)++names;contexts[c];return c;}

struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU{HANDLE hContext;UINT ObjectCount;const D3DKMT_HANDLE*ObjectHandleArray;const UINT64*MonitoredFenceValueArray;};
struct D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU{HANDLE hContext;UINT ObjectCount;const D3DKMT_HANDLE*ObjectHandleArray;const UINT64*MonitoredFenceValueArray;};
struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU{UINT ObjectCount;const D3DKMT_HANDLE*ObjectHandleArray;const UINT64*FenceValueArray;};
struct D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU{UINT ObjectCount;const D3DKMT_HANDLE*ObjectHandleArray;const UINT64*FenceValueArray;HANDLE hAsyncEvent;};
enum{D3DDDI_MONITORED_FENCE=5};
struct D3DDDICB_CREATESYNCHRONIZATIONOBJECT2{struct{int Type;struct{UINT64 InitialFenceValue;void*FenceValueCPUVirtualAddress;UINT EngineAffinity;}MonitoredFence;}Info;D3DKMT_HANDLE hSyncObject;};
struct D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT{D3DKMT_HANDLE hSyncObject;};
struct D3DDDICB_CREATECONTEXTVIRTUAL{UINT NodeOrdinal,EngineAffinity;void*pPrivateDriverData;UINT PrivateDriverDataSize;HANDLE hContext;};
struct D3DDDICB_DESTROYCONTEXT{HANDLE hContext;};
struct ADMISSION_WIN32_CONTEXT_CREATE{UINT Magic,Version,Bytes,Generation;};
enum{ADMISSION_WIN32_CONTEXT_MAGIC=1,ADMISSION_WIN32_CONTEXT_VERSION=1};
static const HANDLE RT=(HANDLE)7;
static std::atomic<HANDLE> refuse_signal{nullptr}; /* the context whose signals the OS refuses */
static HRESULT k_signal(HANDLE d,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU*s){assert(d==RT);if(s->hContext==refuse_signal)return E_FAIL;put(s->hContext,{1,*s->ObjectHandleArray,*s->MonitoredFenceValueArray,0});return S_OK;}
static HRESULT k_wait(HANDLE d,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*s){assert(d==RT);put(s->hContext,{0,*s->ObjectHandleArray,*s->MonitoredFenceValueArray,0});return S_OK;}
static HRESULT k_signal_cpu(HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU*s){cpu_signal(*s->ObjectHandleArray,*s->FenceValueArray);return S_OK;}
static bool refuse_arm; static std::recursive_mutex runtime_lock; static std::thread::id app;
static HRESULT k_wait_cpu(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU*s){assert(s->hAsyncEvent);if(refuse_arm)return E_FAIL;std::lock_guard<std::mutex> l(big);waiters.push_back({*s->ObjectHandleArray,*s->FenceValueArray,(Object*)s->hAsyncEvent});run_locked();return S_OK;}
static HRESULT k_fence(HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2*c){c->hSyncObject=fence_new();c->Info.MonitoredFence.FenceValueCPUVirtualAddress=fences[c->hSyncObject];return S_OK;}
static HRESULT k_fence_gone(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT*d){std::lock_guard<std::mutex> l(big);
 for(auto w=waiters.begin();w!=waiters.end();)w=w->fence==d->hSyncObject?waiters.erase(w):w+1;
 *fences[d->hSyncObject]=~0ull-1;run_locked();return S_OK;} /* whoever still waits for a fence that goes is let through */
static HRESULT k_context(HANDLE d,D3DDDICB_CREATECONTEXTVIRTUAL*c){assert(d==RT);c->hContext=context_new();return S_OK;}
static D3DKMT_HANDLE late; /* a fence that passes in the last moment of a context */
static HRESULT k_context_gone(HANDLE,const D3DDDICB_DESTROYCONTEXT*c){if(late){cpu_signal(late,1);late=0;}std::lock_guard<std::mutex> l(big);contexts.erase(c->hContext);return S_OK;}
struct D3DDDI_DEVICECALLBACKS{
 HRESULT(*pfnCreateContextVirtualCb)(HANDLE,D3DDDICB_CREATECONTEXTVIRTUAL*);HRESULT(*pfnDestroyContextCb)(HANDLE,const D3DDDICB_DESTROYCONTEXT*);
 HRESULT(*pfnCreateSynchronizationObject2Cb)(HANDLE,D3DDDICB_CREATESYNCHRONIZATIONOBJECT2*);HRESULT(*pfnDestroySynchronizationObjectCb)(HANDLE,const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT*);
 HRESULT(*pfnSignalSynchronizationObjectFromGpuCb)(HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU*);HRESULT(*pfnSignalSynchronizationObjectFromCpuCb)(HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMCPU*);
 HRESULT(*pfnWaitForSynchronizationObjectFromCpuCb)(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU*);HRESULT(*pfnWaitForSynchronizationObjectFromGpuCb)(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*);};
static const D3DDDI_DEVICECALLBACKS kernel={k_context,k_context_gone,k_fence,k_fence_gone,k_signal,k_signal_cpu,k_wait_cpu,k_wait};

/* the driver's types the bridge uses */
struct AGX_D3D12_OWNER{std::recursive_mutex lock;HANDLE context=context_new();D3DKMT_HANDLE fence=fence_new();UINT64 value=0;HRESULT result=S_OK;std::atomic<bool> deferred{false};};
struct D3D12DDI_HCOMMANDLIST{void*pDrvPrivate;}; struct D3D12DDI_HCOMMANDQUEUE{void*pDrvPrivate;};
using LONG_=int; static LONG InterlockedExchange(volatile LONG*p,LONG v){return __atomic_exchange_n(p,v,__ATOMIC_SEQ_CST);}
static LONG InterlockedIncrement(volatile LONG*p){return __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST);}
static LONG InterlockedCompareExchange(volatile LONG*p,LONG v,LONG c){__atomic_compare_exchange_n(p,&c,v,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);return c;}
static LONG InterlockedDecrement(volatile LONG*p){return __atomic_sub_fetch(p,1,__ATOMIC_SEQ_CST);}
#include "agx_d3d12_worker.h"
struct Runtime{HANDLE handle;}; struct Callbacks{void(*pfnSetErrorCb)(Runtime,HRESULT);HRESULT(*pfnDestroyContextCb)(HANDLE,const D3DDDICB_DESTROYCONTEXT*);};
struct AgxD3d12Device{const D3DDDI_DEVICECALLBACKS*kernel;Runtime runtime;UINT generation;void*owner;const Callbacks*callbacks;volatile LONG worker_error,blt_presented;SRWLOCK queues_lock;struct AgxD3d12CommandQueue*queues;};
static std::vector<HRESULT> errors; static void AgxD3d12OwnerRecordError(AGX_D3D12_OWNER*,HRESULT){}
/* the runtime: its error callback wants the device lock, which it holds while it destroys a queue */
static void set_error(Runtime,HRESULT e){std::lock_guard<std::recursive_mutex> r(runtime_lock);assert(std::this_thread::get_id()==app);errors.push_back(e);}
static const Callbacks callbacks={set_error,k_context_gone};
//DEVICE_ERROR

struct AgxD3d12CommandQueue{bool gpu_wait;HANDLE runtime;UINT flags;HANDLE context;AgxD3d12Device*device;struct AgxD3d12Ingress*ingress;SRWLOCK ingress_admission;bool ingress_tried;volatile LONG blt_thread;AgxD3d12CommandQueue*next;};
struct AgxD3d12ViewportSet{AgxD3d12ViewportSet*next;UINT count;};
enum:UINT{kCommandCopy=1,kCommandDispatch=2,kCommandDraw=5,kCommandGsBind=10,kCommandHsBind=13,kCommandDsBind=14};
//HEAP_RANGE_TYPES
struct AgxD3d12Dispatch{AgxD3d12HeapRanges*more_ranges;};
struct AgxD3d12Command{UINT kind;int work;union{struct{const AgxD3d12ViewportSet*viewport_set;AgxD3d12Dispatch vs_bind,ps_bind;}draw;AgxD3d12Dispatch dispatch;UINT64 garbage;};};
struct AgxD3d12JobBarrierRecord{int id;};
struct AgxD3d12IndirectState;
struct AgxD3d12CommandList{UINT commands;AgxD3d12Command*command;UINT capacity;AgxD3d12ViewportSet*viewport_set,*viewport_sets;AgxD3d12HeapRanges**heap_ranges;UINT heap_range_count,heap_range_capacity;unsigned char*bundle;SIZE_T bundle_bytes,bundle_capacity;
 AgxD3d12IndirectState*indirect_states;UINT indirect_state_count,indirect_state_capacity,replay;AgxD3d12JobBarrierRecord*job_barriers;UINT job_barrier_count,job_barrier_capacity;};
struct AgxD3d12IndirectState{AgxD3d12CommandList list;};
static volatile LONG g_foreign_textures;
enum{AgxWaitOwnerLock,AgxUmdKernelQueueSignal}; struct AgxUmdWaitScope{AgxUmdWaitScope(int){}}; using AgxUmdKernelScope=AgxUmdWaitScope;
static int AdmissionUmdWaitExecuteBegin(){return 0;} static void AdmissionUmdWaitExecuteEnd(HRESULT){}
static void AgxD3d12OwnerLock(AGX_D3D12_OWNER*o){o->lock.lock();} static void AgxD3d12OwnerUnlock(AGX_D3D12_OWNER*o){o->lock.unlock();}
static void AgxD3d12OwnerMeasureHeapStaging(AGX_D3D12_OWNER*,BOOL){} static void AgxD3d12OwnerStageUploads(AGX_D3D12_OWNER*){}
static HRESULT AgxD3d12QueueWaitForOwner(const D3DDDI_DEVICECALLBACKS*k,HANDLE d,HANDLE c,D3DKMT_HANDLE f,UINT64 v){D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU w={c,1,&f,&v};return k->pfnWaitForSynchronizationObjectFromGpuCb(d,&w);}
static HRESULT AgxD3d12OwnerSubmitForQueue(AGX_D3D12_OWNER*o,HANDLE c){put(o->context,{1,o->fence,++o->value,0});return AgxD3d12QueueWaitForOwner(&kernel,RT,c,o->fence,o->value);}
static void AgxD3d12OwnerDeferredWork(AGX_D3D12_OWNER*o){std::lock_guard<std::recursive_mutex> l(o->lock);o->deferred=true;}
static HRESULT AgxD3d12OwnerSubmitAndWait(AGX_D3D12_OWNER*){abort();}
static HRESULT AgxD3d12OwnerPreparePresent(AGX_D3D12_OWNER*o,void*record,UINT*){put(o->context,{2,0,0,*(int*)record});return S_OK;}
static void AgxD3d12OwnerPresentsEnd(AGX_D3D12_OWNER*,void*,HANDLE){}
static void ReportRejectedQueueError(D3D12DDI_HCOMMANDQUEUE q,HRESULT e){SetDeviceError(((AgxD3d12CommandQueue*)q.pDrvPrivate)->device,e);}
/* ASYNC_PSO: the compiles an Execute waits for; a failed one is its answer */
static std::atomic<HRESULT> pipelines{S_OK};
static HRESULT PipelinesReady(AgxD3d12Device*,UINT,const D3D12DDI_HCOMMANDLIST*){return pipelines;}
/* the replay: one piece of GPU work per command, on the owner's context */
static HRESULT ReplayAndSubmit(AgxD3d12CommandQueue*q,UINT n,const D3D12DDI_HCOMMANDLIST*l,HANDLE c=nullptr){
 auto*o=(AGX_D3D12_OWNER*)q->device->owner;if(FAILED(o->result)){SetDeviceError(q->device,o->result);return o->result;}
 for(UINT i=0;i<n;++i){auto*list=(AgxD3d12CommandList*)l[i].pDrvPrivate;
  for(UINT k=0;k<list->commands;++k){auto&x=list->command[k];int work=x.work;
   if(x.kind==kCommandDraw&&x.draw.viewport_set)work+=(int)x.draw.viewport_set->count;
   if(x.kind==kCommandDraw)for(auto*b:{&x.draw.vs_bind,&x.draw.ps_bind})if(b->more_ranges)work+=(int)b->more_ranges->row[1][0];
   if(x.kind==kCommandDispatch||x.kind==kCommandGsBind||x.kind==kCommandHsBind||x.kind==kCommandDsBind)if(x.dispatch.more_ranges)work+=(int)x.dispatch.more_ranges->row[1][0];
   put(o->context,{2,0,0,work});}
  for(UINT s=0;s<list->indirect_state_count;++s)put(o->context,{2,0,0,1000+(int)list->indirect_states[s].list.viewport_set->count});}
 return AgxD3d12OwnerSubmitForQueue(o,c?c:q->context);}
#include "agx_d3d12_ingress_gate.h"
#include "agx_d3d12_tile_mapping.h"
/* reserved buffers: mapping a tile is a mark in the order of the work, 700 + heap tile (690: NULL) */
#define APIENTRY
#define VOID void
#define APPLE_AGX_GPUVA_WINSYS 1
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
struct AgxD3d12Heap{void*native;UINT64 bytes;struct AgxD3d12TileMapping{AgxD3d12Heap*heap;UINT tile;}*tiles;UINT tile_count;AGX_TILE_GEOMETRY*geometry;};
struct AgxD3d12Resource{AgxD3d12Heap*heap;}; struct AGX_D3D12_BUFFER{void*Resource;};
struct D3D12DDI_HRESOURCE{void*pDrvPrivate;}; struct D3D12DDI_HHEAP{void*pDrvPrivate;}; struct D3D12DDI_HDEVICE{void*pDrvPrivate;};
struct D3D12DDI_TILED_RESOURCE_COORDINATE{UINT X,Y,Z,Subresource;}; struct D3D12DDI_TILE_REGION_SIZE{UINT NumTiles;BOOL UseBox;UINT Width;uint16_t Height,Depth;};
enum D3D12DDI_TILE_RANGE_FLAGS{TILE_NONE=0}; enum D3D12DDI_TILE_MAPPING_FLAGS{MAP_NONE=0};
static AGX_D3D12_BUFFER HeapBuffer(const AgxD3d12Heap*h){return {h->native};}
static HRESULT EnsureHeapBacking(AgxD3d12Device*,AgxD3d12Heap*){return S_OK;}
static HRESULT AgxD3d12OwnerMapReservedTextureTile(AGX_D3D12_OWNER*,const AGX_D3D12_BUFFER*,unsigned,BOOL,unsigned,unsigned,unsigned,const AGX_D3D12_BUFFER*,unsigned){abort();}
static HRESULT AgxD3d12OwnerMapReservedTiles(AGX_D3D12_OWNER*o,const AGX_D3D12_BUFFER*,unsigned,unsigned n,const AGX_D3D12_BUFFER*b,unsigned tile){
 for(unsigned i=0;i<n;++i)put(o->context,{2,0,0,b?700+(int)(tile+i):690});return S_OK;}
static AgxD3d12Device*DeviceOf(D3D12DDI_HDEVICE h){return (AgxD3d12Device*)h.pDrvPrivate;}
static bool IngressWanted(const AgxD3d12CommandQueue*); static HRESULT IngressGate(AgxD3d12CommandQueue*,UINT,UINT,const D3D12DDI_HCOMMANDLIST*,void*);
static void IngressStop(AgxD3d12CommandQueue*); static void IngressFree(AgxD3d12Device*,struct AgxD3d12Ingress*);
'''

MAIN = r'''
/* the runtime's side */
struct Queue:AgxD3d12CommandQueue{Queue(AgxD3d12Device*d):AgxD3d12CommandQueue{}{gpu_wait=true;device=d;context=context_new();QueueListed(this,true);}
 void gone(){DestroyCommandQueue(D3D12DDI_HDEVICE{device},D3D12DDI_HCOMMANDQUEUE{this});}
 void wait(D3DKMT_HANDLE f,UINT64 v){put(context,{0,f,v,0});} void signal(D3DKMT_HANDLE f,UINT64 v){put(context,{1,f,v,0});}
 HRESULT run(UINT n,const D3D12DDI_HCOMMANDLIST*l){
  if(IngressWanted(this)){const HRESULT hr=IngressGate(this,AGX_C2_KIND_EXECUTE,n,l,nullptr);assert(hr!=S_OK||((AGX_D3D12_OWNER*)device->owner)->deferred);if(hr!=S_FALSE)return hr;}
  auto*o=(AGX_D3D12_OWNER*)device->owner;AgxD3d12OwnerLock(o);const HRESULT hr=ReplayAndSubmit(this,n,l);AgxD3d12OwnerUnlock(o);return hr==S_OK?S_FALSE:hr;}};
static AgxD3d12CommandList *list(std::vector<int> work){auto*l=(AgxD3d12CommandList*)HeapAlloc(0,0,sizeof(AgxD3d12CommandList));l->commands=(UINT)work.size();
 l->command=(AgxD3d12Command*)HeapAlloc(0,0,sizeof(AgxD3d12Command)*work.size());for(size_t i=0;i<work.size();++i){l->command[i].kind=kCommandCopy;l->command[i].work=work[i];}return l;}
static void reset(AgxD3d12CommandList*l){FreeViewportSets(l);FreeHeapRanges(l);if(l->indirect_states){HeapFree(0,0,l->indirect_states);l->indirect_states=nullptr;}
 for(UINT i=0;i<l->commands;++i)l->command[i].work=-1;l->commands=0;l->indirect_state_count=0;}
static void gone(AgxD3d12CommandList*l){reset(l);HeapFree(0,0,l->command);HeapFree(0,0,l);}
static HRESULT exec(Queue&q,AgxD3d12CommandList*l){D3D12DDI_HCOMMANDLIST h={l};return q.run(1,&h);}
static HRESULT once(Queue&q,std::vector<int> w){auto*l=list(w);const HRESULT hr=exec(q,l);gone(l);return hr;}  /* freed at once */
static bool until(D3DKMT_HANDLE f,UINT64 v){for(int i=0;i<2000;++i){if(reached(f)>=v)return true;Sleep(1);}return false;}
static std::vector<int> done(){std::lock_guard<std::mutex> l(big);auto g=gpu;gpu.clear();return g;}
static AgxD3d12Device device(AGX_D3D12_OWNER*o){return AgxD3d12Device{&kernel,{RT},1,o,&callbacks,0,0,{},nullptr};}
using V=std::vector<int>;
static const D3D12DDI_HRESOURCE res(AgxD3d12Resource*r){return {r};}
static void map(Queue&q,AgxD3d12Resource*r,AgxD3d12Heap*h,UINT tile,UINT to){ /* the arguments go when the call returns */
 auto*c=new D3D12DDI_TILED_RESOURCE_COORDINATE{tile,0,0,0};auto*s=new UINT(to),*n=new UINT(1);
 UpdateTileMappings({&q},res(r),1,c,nullptr,{h},1,nullptr,s,n,MAP_NONE);delete c;delete s;delete n;}
int main(int argc,char**argv){
 app=std::this_thread::get_id();
 AGX_D3D12_OWNER owner,other;AgxD3d12Device d=device(&owner),p=device(&other);const std::string mode=argc>1?argv[1]:"";
 if(mode=="dormant"){Queue q(&d);auto f=fence_new();q.wait(f,1);
  assert(!IngressWanted(&q)&&once(q,{1})==S_FALSE&&!q.ingress&&!q.ingress_tried&&got("measure-d3d12-ingress")==0);
  if(argc>2){g_foreign_textures=1;assert(!IngressWanted(&q));}  /* the off word */
  return 0;}
 if(mode=="unborn"||mode=="killed"){/* the ends without the worker's own: queued work is dropped here, or left with the worker's lock */
  unborn=mode=="unborn";g_foreign_textures=1;Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{1})==S_OK&&q.ingress->gate.count==1);
  alarm(20);if(unborn){q.gone();assert(!q.ingress&&done().empty());std::lock_guard<std::mutex> l(live_lock);assert(live==2);return 0;} /* the thread's own block and event */
  Sleep(20);AcquireSRWLockExclusive(&q.ingress->lock);killed=(Object*)q.ingress->worker->Thread;SetEvent(killed.load());
  IngressStop(&q);assert(got("measure-d3d12-ingress-total")==1);_exit(0);}
 if(mode!="always")g_foreign_textures=1;
 {/* nothing pending: at once. Then a wait: held until its signal, before the application's fence, list reset at once */
  Queue q(&d);auto f=fence_new(),g=fence_new();
  assert(once(q,{1})==S_FALSE&&done()==V({1}));
  q.wait(f,1);auto*l=list({2,3});
  auto*set=(AgxD3d12ViewportSet*)HeapAlloc(0,0,sizeof(AgxD3d12ViewportSet));set->count=16;
  auto*first=(AgxD3d12ViewportSet*)HeapAlloc(0,0,sizeof(AgxD3d12ViewportSet));first->count=2;set->next=first;l->viewport_sets=l->viewport_set=set;
  l->command[0].kind=l->command[1].kind=kCommandDraw;l->command[0].draw.viewport_set=first;l->command[1].draw.viewport_set=set;
  l->indirect_states=(AgxD3d12IndirectState*)HeapAlloc(0,0,sizeof(AgxD3d12IndirectState));l->indirect_state_count=1;l->indirect_states[0].list.viewport_set=first;
  assert(exec(q,l)==S_OK);reset(l);q.signal(g,1);
  Sleep(30);assert(done().empty()&&reached(g)==0);
  {std::lock_guard<std::mutex> b(big);gpu_busy=true;}cpu_signal(f,1);
  Sleep(30);assert(reached(g)==0);                       /* replayed, not complete: the fence waits for the GPU */
  {std::lock_guard<std::mutex> b(big);gpu_busy=false;run_locked();}
  assert(until(g,1)&&done()==V({4,19,1002}));gone(l);
  assert(once(q,{5})!=E_FAIL);q.signal(g,2);assert(until(g,2)&&done()==V({5}));
  q.gone();}
 {/* a stage's ranges beyond the record's own go with the list: a replay after its Reset reads the copies */
  Queue q(&d);auto f=fence_new(),g=fence_new();q.wait(f,1);auto*l=list({1,1,1,1,1,1});
  AgxD3d12HeapRanges*set[20];for(UINT i=0;i<20;++i){set[i]=NewHeapRanges(l,2+i%3);set[i]->row[1][0]=100*(i+1);}
  l->command[0].kind=kCommandDraw;l->command[0].draw.vs_bind.more_ranges=set[1];l->command[0].draw.ps_bind.more_ranges=set[19];
  const UINT kinds[4]={kCommandDispatch,kCommandGsBind,kCommandHsBind,kCommandDsBind};
  for(UINT i=0;i<4;++i){l->command[1+i].kind=kinds[i];l->command[1+i].dispatch.more_ranges=set[2+i];}
  assert(exec(q,l)==S_OK);for(auto*s:set)s->row[1][0]=7;gone(l);q.signal(g,1);cpu_signal(f,1);
  assert(until(g,1)&&done()==V({2201,301,401,501,601,1}));q.gone();}
 {/* two devices: the consumer's Execute comes before the producer's */
  Queue consumer(&d),producer(&p);auto f=fence_new(),g=fence_new();
  consumer.wait(f,1);assert(once(consumer,{20})==S_OK);consumer.signal(g,1);
  Sleep(10);assert(done().empty());
  (void)once(producer,{10});producer.signal(f,1);
  assert(until(g,1)&&done()==V({10,20}));consumer.gone();producer.gone();}
 {/* one device, one owner context: the producer stands behind the waiting consumer and must still run */
  Queue consumer(&d),producer(&d);auto f=fence_new(),g=fence_new();
  consumer.wait(f,1);assert(once(consumer,{21})==S_OK&&once(consumer,{22})==S_OK);consumer.signal(g,1);
  (void)once(producer,{11});producer.signal(f,1);
  assert(until(g,1)&&done()==V({11,21,22}));consumer.gone();producer.gone();}
 {/* order in one queue, a Present among the Executes, a second wait between them */
  Queue q(&d);auto f=fence_new(),h=fence_new(),g=fence_new();int present=32;
  q.wait(f,1);assert(once(q,{31})==S_OK&&IngressGate(&q,AGX_C2_KIND_PRESENT,0,nullptr,&present)==S_OK);q.wait(h,1);assert(once(q,{33})==S_OK);q.signal(g,1);
  cpu_signal(f,1);Sleep(30);assert(done()==V({31,32})&&reached(g)==0);
  cpu_signal(h,1);assert(until(g,1)&&done()==V({33}));q.gone();}
 {/* many threads on one queue: nothing lost or refused */
  Queue q(&d);auto f=fence_new(),g=fence_new();q.wait(f,1);std::vector<std::thread> t;
  for(int i=0;i<8;++i)t.emplace_back([&]{for(int k=0;k<50;++k)assert(once(q,{7})==S_OK);});
  for(auto&x:t)x.join();q.signal(g,1);cpu_signal(f,1);assert(until(g,1)&&done()==V(400,7));q.gone();}
 assert(errors.empty()&&got("measure-d3d12-ingress-fail")==0);
 {/* the OS refuses the event: the work still runs and the fence still passes */
  Queue q(&d);auto f=fence_new(),g=fence_new();refuse_arm=true;q.wait(f,1);assert(once(q,{41})==S_OK);refuse_arm=false;
  q.signal(g,1);for(int i=0;i<200&&!got("measure-d3d12-ingress-fail");++i)Sleep(5);
  assert(done()==V({41})&&reached(g)==0);cpu_signal(f,1);assert(until(g,1));q.gone();}
 assert(errors.empty());
 for(int refused=0;refused<2;++refused){/* a replay that runs without its wait and fails while the work before it is on the GPU:
   * its egress follows that work; only when the OS refuses the signal does the CPU let the queue go */
  Queue q(&d);auto f=fence_new(),g=fence_new();const int replays=got("measure-d3d12-ingress-replay");
  auto replayed=[&](int n){for(int i=0;i<2000&&got("measure-d3d12-ingress-replay")<replays+n;++i)Sleep(1);assert(got("measure-d3d12-ingress-replay")==replays+n);};
  {std::lock_guard<std::mutex> b(big);gpu_busy=true;}
  q.wait(f,1);assert(once(q,{42})==S_OK);cpu_signal(f,1);replayed(1);
  {std::lock_guard<std::recursive_mutex> o(owner.lock);owner.result=E_FAIL;}
  if(refused)refuse_signal=q.ingress->egress_context;
  refuse_arm=true;assert(once(q,{43})==S_OK);refuse_arm=false;q.signal(g,1);replayed(2);Sleep(20);
  assert(done().empty()&&reached(g)==(refused?1u:0u));
  {std::lock_guard<std::mutex> b(big);gpu_busy=false;run_locked();}
  assert(until(g,1)&&done()==V({42}));refuse_signal=nullptr;owner.result=S_OK;
  q.gone();assert(errors==std::vector<HRESULT>({E_FAIL})&&!d.worker_error);errors.clear();}
 {/* tile mappings keep their place among deferred Executes; a copy reads what the update before it wrote */
  Queue q(&d);auto f=fence_new(),g=fence_new();int native=0;
  AgxD3d12Heap::AgxD3d12TileMapping ta[4]={},tb[4]={};AgxD3d12Heap heap{&native,4*0x10000,nullptr,0,nullptr},ha{&native,4*0x10000,ta,4,nullptr},hb{&native,4*0x10000,tb,4,nullptr};
  AgxD3d12Resource a{&ha},b{&hb};D3D12DDI_TILED_RESOURCE_COORDINATE two={2,0,0,0},one={1,0,0,0};D3D12DDI_TILE_REGION_SIZE size={1,FALSE,0,0,0};
  map(q,&a,&heap,2,1);assert(done()==V({701})&&ta[2].heap==&heap&&ta[2].tile==1);          /* nothing pending: now */
  q.wait(f,1);assert(once(q,{71})==S_OK);map(q,&a,&heap,2,3);CopyTileMappings({&q},res(&b),&one,res(&a),&two,&size,MAP_NONE);
  assert(once(q,{72})==S_OK);q.signal(g,1);Sleep(30);assert(done().empty()&&ta[2].tile==1&&!tb[1].heap);
  cpu_signal(f,1);assert(until(g,1)&&done()==V({71,703,703,72})&&ta[2].tile==3&&tb[1].heap==&heap&&tb[1].tile==3);
  map(q,&a,nullptr,9,0);assert(errors.size()==1);errors.clear();                             /* past the resource */
  q.wait(f,2);assert(once(q,{73})==S_OK);map(q,&a,&heap,0,0);q.gone();assert(done().empty()&&ta[0].heap==nullptr);}
 {/* a wait that never ends: the queue goes, its work with it, and the application's fence does not claim it ran */
  Queue q(&d);auto f=fence_new(),g=fence_new();q.wait(f,1);assert(once(q,{51})==S_OK&&once(q,{52})==S_OK);q.signal(g,1);
  late=f;q.gone();assert(done().empty()&&!q.ingress&&reached(f)==1&&reached(g)==0);}
 {/* the queue goes while passed work is pending: that work runs, the work behind an open wait does not */
  Queue q(&d);auto f=fence_new(),h=fence_new();q.wait(f,1);assert(once(q,{53})==S_OK&&once(q,{54})==S_OK);q.wait(h,1);assert(once(q,{55})==S_OK);
  std::atomic<bool> held{false};std::thread t([&]{std::lock_guard<std::recursive_mutex> l(owner.lock);held=true;Sleep(50);});
  while(!held)Sleep(1);
  cpu_signal(f,1);q.gone();t.join();assert(done()==V({53,54}));}
 assert(errors.empty());
 {/* a pipeline of a deferred Execute did not compile: nothing of it runs, the error is reported, the queue goes on */
  Queue q(&d);auto f=fence_new(),g=fence_new();q.wait(f,1);assert(once(q,{57})==S_OK);q.signal(g,1);
  pipelines=E_OUTOFMEMORY;cpu_signal(f,1);assert(until(g,1)&&done().empty()&&errors.empty());pipelines=S_OK;
  q.gone();assert(errors==std::vector<HRESULT>({E_OUTOFMEMORY})&&!d.worker_error);errors.clear();}
 {/* the device is lost in a deferred replay: the error is reported, later work refused, nothing hangs */
  Queue q(&d);auto f=fence_new(),g=fence_new();q.wait(f,1);assert(once(q,{61})==S_OK&&once(q,{62})==S_OK);q.signal(g,1);
  owner.result=DXGI_ERROR_DEVICE_HUNG;cpu_signal(f,1);assert(until(g,1)&&done().empty());
  assert(errors.empty()&&once(q,{63})==DXGI_ERROR_DEVICE_HUNG&&errors==std::vector<HRESULT>({DXGI_ERROR_DEVICE_HUNG}));
  assert(once(q,{64})==DXGI_ERROR_DEVICE_REMOVED&&done().empty());q.gone();errors.clear();}
 owner.result=S_OK;
 {/* the device is removed while the worker replays, and an application thread sees it first: the entry is freed once */
  Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{66})==S_OK&&once(q,{67})==S_OK);
  {std::lock_guard<std::recursive_mutex> o(owner.lock);cpu_signal(f,1);Sleep(50); /* the worker stands in its replay */
   {std::lock_guard<std::mutex> l(big);*fences[q.ingress->ingress_fence]=~0ull;}
   assert(once(q,{68})==DXGI_ERROR_DEVICE_REMOVED);assert(q.ingress->gate.state==AGX_C2_REMOVED&&q.ingress->gate.count==2);}
  for(int i=0;i<2000;++i){AcquireSRWLockExclusive(&q.ingress->lock);const bool empty=!q.ingress->gate.count;ReleaseSRWLockExclusive(&q.ingress->lock);if(empty)break;Sleep(1);}
  assert(q.ingress->gate.dropped==2&&!q.ingress->gate.replayed);q.gone();done();errors.clear();}
 owner.result=DXGI_ERROR_DEVICE_HUNG;
 {/* the same while the runtime destroys the queue under its lock: no deadlock, reported by the destroying thread */
  Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{65})==S_OK);
  std::lock_guard<std::recursive_mutex> r(runtime_lock);cpu_signal(f,1);Sleep(30);q.gone();
  assert(errors==std::vector<HRESULT>({DXGI_ERROR_DEVICE_HUNG})&&!d.worker_error);}
 std::lock_guard<std::mutex> l(live_lock);
 if(live)fprintf(stderr,"%d allocations left\n",live);
 return live?1:0;}
'''


def bridge():
    text = DDI.read_text()
    start = text.index('/* C84: work of an Execute starts only after')
    end = text.index('#endif\n/* EXP1822: one replay and its submission', start)
    free = re.search(r'static void FreeViewportSets\(.*?\n\}\n', text, re.S).group(0)
    tiles = text[text.index('struct AgxTileEmit {'):text.index("/* C53 T2D: D3D12_PACKED_MIP_INFO's")]
    listed = re.search(r'static void QueueListed\(.*?\n\}\n', text, re.S).group(0)
    destroy = re.search(r'static VOID APIENTRY DestroyCommandQueue\(.*?\n\}\n', text, re.S).group(0)
    return heap_ranges.lists(text) + free + tiles + listed + destroy + text[start:end]


def device_error():
    text = DDI.read_text()
    start = text.index('static thread_local bool t_ingress_worker;')
    setter = text.index('static void SetDeviceError(', start)
    return text[start:text.index('\n}\n', setter) + 3]


class QueueIngress(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(prefix='queue-ingress-')
        src, cls.exe = Path(cls.dir.name) / 't.cpp', Path(cls.dir.name) / 't'
        src.write_text(SHIM.replace('//DEVICE_ERROR', device_error()).replace('//HEAP_RANGE_TYPES', heap_ranges.types(DDI.read_text())) + bridge() + MAIN)
        p = subprocess.run(['c++', '-std=c++17', '-g', '-fsanitize=address,undefined', '-I', str(D3D12), str(src),
                            '-o', str(cls.exe)], capture_output=True, text=True)
        if p.returncode:
            raise AssertionError(p.stderr[-6000:])

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_model(self, *args, switch=None):
        env = {k: v for k, v in os.environ.items() if k != 'APPLE_AGX_D3D12_QUEUE_INGRESS'}
        if switch is not None:
            env['APPLE_AGX_D3D12_QUEUE_INGRESS'] = switch
        p = subprocess.run([str(self.exe), *args], env=env, capture_output=True, text=True, timeout=120)
        self.assertEqual(p.returncode, 0, p.stderr[-4000:])

    def test_orders_both_timelines(self):
        self.run_model()

    def test_always_needs_no_foreign_texture(self):
        self.run_model('always', switch='2')

    def test_dormant_without_a_foreign_texture(self):
        self.run_model('dormant')

    def test_ends_without_the_worker(self):
        self.run_model('unborn')   # DllMain: what the worker would have dropped is dropped
        self.run_model('killed')   # process exit: the worker died inside its own lock

    def test_off_word(self):
        self.run_model('dormant', 'foreign', switch='0')

    def test_driver_entry_points_use_the_bridge(self):
        text = DDI.read_text()

        def body(head):
            start = text.index(head)
            return text[start:text.index('\n}\n', start)]
        execute = body('static VOID APIENTRY ExecuteCommandLists(')
        self.assertLess(execute.index('IngressGate(queue, AGX_C2_KIND_EXECUTE, count, lists, nullptr) != S_FALSE) return;'),
                        execute.index('AgxD3d12OwnerLock(owner);'))
        present = body('static VOID APIENTRY Present(')
        self.assertLess(present.index('gate = IngressGate(queue, AGX_C2_KIND_PRESENT, 0, nullptr, source->heap->presentation);'),
                        present.index('AgxD3d12OwnerPreparePresent('))
        opened = body('static HRESULT APIENTRY OpenHeapAndResource(')
        self.assertLess(opened.index('if (FAILED(hr)) return hr;'), opened.index('InterlockedIncrement(&g_foreign_textures);'))
        admit = body('static HRESULT IngressAdmit(')
        self.assertLess(admit.index('AgxD3d12OwnerDeferredWork('), admit.index('IngressSignalGpu('))
        # the one call of the runtime's error callback is SetDeviceError's
        self.assertEqual(text.count('->pfnSetErrorCb('), 1)


if __name__ == '__main__':
    unittest.main()
