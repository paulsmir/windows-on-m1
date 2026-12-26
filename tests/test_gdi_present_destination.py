"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

GDI-2. With Wom1GdiAccel=1 Windows names the window's shared surface as the
destination of a blt present (DXGI_DDI_ARG_PRESENT.hDstResource, the D3D12 DDI's
hDstResource). EXP3342: D3D10/11 refused the call and the window stayed empty;
D3D12, and with it D3D9, dropped the handle, so dxgkrnl copied to staging and
waited for that copy with the device lock held exclusively, while the copy stood
behind the ingress bridge whose worker needs that lock: a process that hangs and
cannot be ended. Checked with the driver's own functions: the destination's
kernel handle reaches the kernel, mapped and resident first; without one the
bridge has let the queue go before the call returns; a wrong destination never
reaches the kernel; with the switch off every answer is the one of the driver
before it, and nothing waits or touches a destination.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from tests import test_d3d12_queue_ingress as ingress

ROOT = Path(__file__).resolve().parents[1]
AGX = ROOT / 'drivers/apple-agx'
WINSYS = AGX / 'mesa/winsys'
UMD = AGX / 'render-admission/umd/src'
BIT = re.search(r'#define AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL (0x[0-9a-f]+u)',
                (AGX / 'shared/include/apple_agx_win32_device_info.h').read_text()).group(1)


def function(path, head):
    text = path.read_text().replace('\r\n', '\n')
    assert text.count(head) == 1, (path, head, text.count(head))
    start = text.index(head)
    return text[start:text.index('\n}\n', start) + 3]


def build_and_run(source, *args, include=()):
    with tempfile.TemporaryDirectory(prefix='gdi-present-') as tmp:
        src, exe = Path(tmp) / 't.cpp', Path(tmp) / 't'
        src.write_text(source)
        built = subprocess.run(['c++', '-std=c++17', '-g', '-fsanitize=address,undefined', *include, str(src), '-o', str(exe)],
                               capture_output=True, text=True)
        if built.returncode:
            raise AssertionError(built.stderr[-6000:])
        env = {k: v for k, v in os.environ.items() if k != 'APPLE_AGX_D3D12_QUEUE_INGRESS'}
        return [subprocess.run([str(exe), a], env=env, capture_output=True, text=True, timeout=60) for a in args]


def once(text, old, new):
    assert text.count(old) == 1, (old, text.count(old))
    return text.replace(old, new)


D3D12_TYPES = r'''
#define AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL @@BIT@@
constexpr HRESULT E_NOTIMPL=(HRESULT)0x80004001;
struct DXGI_DDI_PRESENT_FLAGS{UINT Value;};
struct D3D12DDI_ARG_PRESENTSURFACE{D3D12DDI_HRESOURCE hSurface;UINT SubResourceIndex;};
struct D3D12DDIARG_PRESENT_0001{const D3D12DDI_ARG_PRESENTSURFACE*phSurfacesToPresent;UINT SurfacesToPresent;D3D12DDI_HRESOURCE hDstResource;UINT DstSubResourceIndex;DXGI_DDI_PRESENT_FLAGS Flags;int FlipInterval;};
struct D3D12DDI_PRESENT_0003{D3DKMT_HANDLE hSrcAllocation,hDstAllocation;HANDLE hContext;UINT BroadcastContextCount;BOOL AddedGpuWork;UINT BackBufferMultiplicity;};
struct AGX_D3D12_PRESENTATION{int work;struct{UINT KernelAllocation;}Resource;struct{struct{uint64_t Token;}Transport;}RenderBuffer;};
static bool AsyncPsoEnabled(){return false;}
static HRESULT list_error; static void ListError(AgxD3d12CommandList*,HRESULT e){list_error=e;}
struct OwnerLock{AGX_D3D12_OWNER*o;OwnerLock(AGX_D3D12_OWNER*p):o(p){o->lock.lock();}~OwnerLock(){o->lock.unlock();}};
static std::vector<uint64_t> settled; static int settle_answer=1;
static int AdmissionUmdGpuvaPresentDestination(void*,uint64_t token){settled.push_back(token);return settle_answer;}
#define APPLE_AGX_GPUVA_WINSYS 1
enum{AgxUmdKernelSignal}; static void AdmissionUmdKernelEnter(int){} static void AdmissionUmdKernelLeave(){}
#define ERROR_TIMEOUT 1460
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
static void HeapFreeSpans(AgxD3d12Heap*){} static void HeapDies(AgxD3d12Device*,AgxD3d12Heap*){}
/* the release of an allocation: no packet of the kernel (90 and up) that names it may still be queued */
static std::vector<int> released; static bool may_be_queued;
static void AgxD3d12OwnerDestroyPresentationTexture(AGX_D3D12_OWNER*,void*p){std::lock_guard<std::mutex> l(big);
 if(!may_be_queued)for(auto&c:contexts)for(auto&k:c.second)assert(k.kind!=2||k.work<90);released.push_back(((AGX_D3D12_PRESENTATION*)p)->work);}
'''

D3D12_MAIN = r'''
/* The runtime executes the list of the present (21); then dxgkrnl's present, with the device lock held: the packet goes on
 * the context it was given, and the thread waits for it when it is a copy to staging (no destination), or when a wait of
 * the device is "unordered", that is not passed and its signal in no queue. False: still waiting after two seconds. */
static void runtime_list(Queue&q){const HRESULT hr=once(q,{21});assert(SUCCEEDED(hr));}
static bool kernel_present(const D3D12DDI_PRESENT_0003&o,int work){
 std::lock_guard<std::mutex> device(device_lock);bool flush=!o.hDstAllocation;
 {std::lock_guard<std::mutex> l(big);for(auto&c:contexts)for(auto&p:c.second)if(!p.kind&&*fences[p.fence]<p.value){
  bool ordered=false;for(auto&e:contexts)for(auto&s:e.second)ordered|=s.kind==1&&s.fence==p.fence&&s.value>=p.value;flush|=!ordered;}}
 put(o.hContext,{2,0,0,work});if(!flush)return true;
 for(int i=0;i<2000;++i){{std::lock_guard<std::mutex> l(big);for(int w:gpu)if(w==work)return true;}Sleep(1);}
 return false;}
int main(int,char**argv){
 app=std::this_thread::get_id();const bool on=std::string(argv[1])=="on";
 AGX_D3D12_OWNER owner;owner.Runtime.Screen.Info.Features=on?AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL:~AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL;
 owner.Runtime.KernelCallbacks=&kernel;owner.Runtime.RuntimeDevice.handle=RT;
 AgxD3d12Device d=device(&owner);AgxD3d12CommandList l{};l.device=&d;
 AGX_D3D12_PRESENTATION back{32,{501},{{71}}},window{0,{601},{{81}}};
 AgxD3d12Heap hb{},hw{},plain{};hb.presentation=&back;hb.allocation=501;hw.presentation=&window;hw.allocation=601;
 AgxD3d12Resource b{&hb},w{&hw},x{&plain};
 D3D12DDI_ARG_PRESENTSURFACE s={{&b},0};
 bool lost=false; /* the present itself finds the device removed */
 auto present=[&](Queue&q,AgxD3d12Resource*to,UINT flags,UINT sub=0){D3D12DDIARG_PRESENT_0001 a={&s,1,{to},sub,{flags},0};
  D3D12DDI_PRESENT_0003 o;memset(&o,0xcc,sizeof(o));list_error=S_OK;Present({&l},{&q},&a,&o);
  if(lost){assert(list_error==DXGI_ERROR_DEVICE_REMOVED);return o;}
  assert(list_error==S_OK&&o.hSrcAllocation==501&&o.hContext==q.context&&!o.AddedGpuWork&&o.BackBufferMultiplicity==1&&!o.BroadcastContextCount);return o;};
 for(int bridged=0;bridged<2;++bridged){g_foreign_textures=bridged;Queue q(&d);
  /* a flip is never touched, whatever is named */
  assert(!present(q,&w,2).hDstAllocation&&!present(q,nullptr,2).hDstAllocation&&settled.empty()&&!got("measure-present-destination"));
  assert(present(q,&w,1).hDstAllocation==(on?601u:0u));assert(settled==(on?std::vector<uint64_t>{81}:std::vector<uint64_t>{}));settled.clear();
  /* not a window's surface: Windows decides, the kernel sees no wrong handle */
  assert(!present(q,nullptr,1).hDstAllocation&&!present(q,&x,1).hDstAllocation&&!present(q,&b,1).hDstAllocation&&!present(q,&w,1,1).hDstAllocation&&settled.empty());
  if(on){settle_answer=0;assert(!present(q,&w,1).hDstAllocation);settle_answer=1;settled.clear();}
  assert(on||!got("measure-present-destination"));done();receipts.clear();q.gone();}
 if(on)for(int named=0;named<2;++named){/* the bridge defers the list too, and only its worker ends the queue's wait (EXP3373) */
  receipts.clear();d.blt_presented=0;Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{31})==S_OK);
  std::thread later([&]{Sleep(50);cpu_signal(f,1);});
  auto o=present(q,named?&w:nullptr,1);assert(o.hDstAllocation==(named?601u:0u));assert(d.blt_presented&&once(q,{21})==S_FALSE);
  assert(got("measure-present-bridge-wait")>=1);assert(kernel_present(o,90));later.join();
  for(int i=0;i<2000&&gpu_count()<4;++i)Sleep(1);assert(done()==V({31,32,21,90}));
  /* this thread signals the fence only later: every call comes back after a look, deferred, and nothing passes the wait */
  auto h=fence_new();q.wait(h,1);const auto t=std::chrono::steady_clock::now();assert(once(q,{33})==S_OK);
  assert(std::chrono::steady_clock::now()-t<std::chrono::milliseconds(1900));present(q,&w,2);assert(once(q,{34})==S_OK);
  present(q,&w,1);std::thread other([&]{assert(once(q,{35})==S_OK);});other.join();assert(done().empty());
  cpu_signal(h,1);runtime_list(q);for(int i=0;i<2000&&gpu_count()<6;++i)Sleep(1);assert(done()==V({33,32,34,32,35,21}));q.gone();}
 if(on){/* another queue of the device: what the bridge holds from before the first blt, and what a thread executes during one */
  d.blt_presented=0;Queue q(&d),r(&d);auto f=fence_new(),g=fence_new();r.wait(f,1);assert(once(r,{101})==S_OK);
  std::thread later([&]{Sleep(50);cpu_signal(f,1);});auto o=present(q,&w,1);runtime_list(q);assert(r.ingress->gate.replayed==1&&!r.ingress->gate.count);assert(kernel_present(o,91));later.join();
  for(int i=0;i<2000&&gpu_count()<4;++i)Sleep(1);assert(done().size()==4);
  r.wait(g,1);std::thread busy([&]{assert(once(r,{102})==S_FALSE);});Sleep(50);
  /* a queue made and gone while the others wait */
  {Queue s(&d);s.gone();}
  o=present(q,&w,1);std::thread soon([&]{Sleep(100);cpu_signal(g,1);});runtime_list(q);assert(kernel_present(o,92));busy.join();soon.join();
  for(int i=0;i<2000&&gpu_count()<4;++i)Sleep(1);assert(done().size()==4);
  r.gone();assert(d.queues==&q);q.gone();assert(!d.queues);}
 receipts.clear();
 {/* off: Present and its list come back at once, as before the switch */
  Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{41})==S_OK);
  if(!on){present(q,&w,1);runtime_list(q);present(q,nullptr,1);runtime_list(q);assert(done().empty()&&!got("measure-present-bridge-wait")&&!d.blt_presented);}
  cpu_signal(f,1);
  q.gone();done();}
 if(on){/* the device is lost while the application waits for the bridge: the wait ends */
  d.blt_presented=0;lost=true;Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{51})==S_OK);
  std::thread later([&]{Sleep(50);{std::lock_guard<std::recursive_mutex> o(owner.lock);owner.result=DXGI_ERROR_DEVICE_HUNG;}cpu_signal(f,1);});
  present(q,nullptr,1);once(q,{21});later.join();q.gone();owner.result=S_OK;done();}
 if(on){/* removed, and nobody signals the event the worker sleeps on: the wait ends all the same, and the worker lets the queue go */
  d.blt_presented=0;Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{61})==S_OK);
  std::thread later([&]{Sleep(50);std::lock_guard<std::mutex> l(big);*fences[q.ingress->ingress_fence]=~0ull;});
  present(q,nullptr,1);once(q,{21});later.join();
  for(int i=0;i<2000;++i){AcquireSRWLockExclusive(&q.ingress->lock);const bool empty=!q.ingress->gate.count;ReleaseSRWLockExclusive(&q.ingress->lock);if(empty)break;Sleep(1);}
  assert(q.ingress->gate.dropped==1&&done().empty());q.gone();}
 if(on){/* removed while the worker is held up in its replay: it can answer nobody, the fence does */
  d.blt_presented=0;Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{65})==S_OK);
  owner.lock.lock();cpu_signal(f,1);Sleep(50); /* this thread has the owner lock, the worker wants it */
  std::thread later([&]{Sleep(50);std::lock_guard<std::mutex> l(big);*fences[q.ingress->ingress_fence]=~0ull;});
  present(q,nullptr,1);once(q,{21});later.join();assert(!q.ingress->gate.replayed&&!q.ingress->gate.dropped);owner.lock.unlock();q.gone();done();}
 if(on){/* a wait of more than one look: still behind the rendering */
  lost=false;d.blt_presented=0;Queue q(&d);auto f=fence_new();q.wait(f,1);assert(once(q,{71})==S_OK);
  std::thread later([&]{Sleep(1300);cpu_signal(f,1);});auto o=present(q,nullptr,1);runtime_list(q);assert(kernel_present(o,92));later.join();assert(done()==V({71,32,21,92}));q.gone();}
 /* the kernel's copy is queued behind our back: neither side is released before it has ended */
 auto busy=[](bool b){std::lock_guard<std::mutex> l(big);gpu_busy=b;if(!b)run_locked();};
 using R=std::vector<int>;
 const std::string end="measure-present-end";
 for(int side=0;side<2;++side)for(int bridged=0;bridged<2;++bridged){
  Queue q(&d);auto f=fence_new();released.clear();receipts.clear();AgxD3d12Heap mine=side?hw:hb,other=side?hb:hw;int native;mine.native=other.native=&native;
  if(on){auto o=present(q,&w,1);runtime_list(q);busy(true);assert(kernel_present(o,93));
   if(bridged){q.wait(f,1);assert(once(q,{81})==S_OK);} /* the bridge's worker needs the owner lock to let the queue come to the second */
   present(q,&w,1);
   std::thread later([&]{Sleep(150);busy(false);cpu_signal(f,1);});
   ReleaseHeap(&d,&mine);later.join();assert(got(end.c_str())==1);
   ReleaseHeap(&d,&other);assert(released==(side?R{0,32}:R{32,0})&&got(end.c_str())==2);
   ReleaseHeap(&d,&(mine=hw));}
  else{ReleaseHeap(&d,&mine);ReleaseHeap(&d,&other);assert(released.size()==2&&!got(end.c_str()));busy(false);cpu_signal(f,1);}
  q.gone();done();}
 if(on){int native;
  {/* the queue goes first: its copies end with it, and nobody asks its context afterwards */
   Queue q(&d);auto f=fence_new();released.clear();receipts.clear();AgxD3d12Heap s1=hb,d1=hw;s1.native=d1.native=&native;
   {auto o=present(q,&w,1);runtime_list(q);busy(true);assert(kernel_present(o,94));}
   std::thread later([&]{Sleep(150);busy(false);});q.gone();later.join();assert(done()==V({32,21,94})&&got(end.c_str())==1);
   ReleaseHeap(&d,&s1);ReleaseHeap(&d,&d1);assert(released==R({32,0})&&got(end.c_str())==1&&!owner.Blts);}
  {/* two queues presented it: both are waited for */
   Queue q(&d),r(&d);released.clear();receipts.clear();AgxD3d12Heap d1=hw,s1=hb;s1.native=d1.native=&native;busy(true);
   assert(kernel_present(present(q,&w,1),95)&&kernel_present(present(r,&w,1),96));std::thread later([&]{Sleep(150);busy(false);});
   const int before=live;ReleaseHeap(&d,&d1);later.join();assert(got(end.c_str())==2&&live==before-2); /* both notes, no event left */
   ReleaseHeap(&d,&s1);q.gone();r.gone();done();}
  {/* the device is removed and signals no event: seen in the value */
   Queue q(&d);released.clear();AgxD3d12Heap d1=hw,s1=hb;s1.native=d1.native=&native;busy(true);assert(kernel_present(present(q,&w,1),97));
   std::thread later([&]{Sleep(150);std::lock_guard<std::mutex> l(big);for(auto&x:fences)*x.second=~0ull;});may_be_queued=true;
   const auto t=std::chrono::steady_clock::now();ReleaseHeap(&d,&d1);later.join();
   assert(std::chrono::steady_clock::now()-t<std::chrono::milliseconds(2000));
   {std::lock_guard<std::mutex> l(big);contexts[q.context].clear();}busy(false);ReleaseHeap(&d,&s1);q.gone();}
  {/* a queue the application stopped for good: the release comes back */
   AGX_D3D12_OWNER fresh;fresh.Runtime=owner.Runtime;AgxD3d12Device e=device(&fresh);l.device=&e;
   Queue q(&e);released.clear();AgxD3d12Heap d1=hw;d1.native=&native;busy(true);assert(kernel_present(present(q,&w,1),98));
   ReleaseHeap(&e,&d1);assert(released==R({0}));busy(false);AgxD3d12Heap s1=hb;s1.native=&native;ReleaseHeap(&e,&s1);q.gone();assert(!fresh.Blts);}
 }
 return 0;}
'''

D3D10 = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
typedef int32_t HRESULT; typedef unsigned UINT; typedef int BOOL; typedef void*PVOID; typedef uintptr_t UINT_PTR;
#define S_OK 0
#define TRUE 1
#define FALSE 0
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_FAIL ((HRESULT)0x80004005)
#define SUCCEEDED(h) ((h)>=0)
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define ZeroMemory(p,n) memset(p,0,n)
#define APPLE_AGX_GPUVA_WINSYS 1
#define ADMISSION_UMD_RESOURCE_MAGIC 7u
#define AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL @@BIT@@
enum{DXGI_DDI_FLIP_INTERVAL_IMMEDIATE=0,DXGI_DDI_FLIP_INTERVAL_ONE=1};
struct DXGI_DDI_ARG_PRESENT{uintptr_t hDevice,hSurfaceToPresent;UINT SrcSubResourceIndex;uintptr_t hDstResource;UINT DstSubResourceIndex;void*pDXGIContext;struct{UINT Value;}Flags;int FlipInterval;};
struct ADMISSION_UMD_RESOURCE{UINT Magic,KernelAllocation;}; struct ADMISSION_UMD_DEVICE{void*KernelContext;struct{void*handle;}RuntimeDevice;};
typedef uintptr_t ULONG_PTR; struct D3D10DDI_HDEVICE{void*pDrvPrivate;}; struct D3D10DDI_HRESOURCE{void*pDrvPrivate;};
#define FAILED(h) ((h)<0)
struct DXGIDDICB_PRESENT{UINT hSrcAllocation,hDstAllocation;void*pDXGIContext,*hContext;};
struct Adapter{struct{struct{UINT Features;}DeviceInfo;}Runtime;}; enum{AgxD3d10DeviceRuntimeReady=1,AgxD3d10DeviceReady=3,AgxD3d10DeviceRuntimeReleased=5};
struct pipe_context{void(*flush)(pipe_context*,void*,UINT);};struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE;
struct AGX_D3D10_WINDOWS_DEVICE{int Stage;Adapter*Adapter;ADMISSION_UMD_DEVICE Runtime;pipe_context*Context;AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE*PendingPresentations;BOOL BltPresented;};
struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE{AGX_D3D10_WINDOWS_DEVICE*Device;ADMISSION_UMD_RESOURCE Resource;struct{struct{uint64_t Token;}Transport;}RenderBuffer;void*Private,*Chroma,*RenderResource;AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE*Next;};
struct Device{AGX_D3D10_WINDOWS_DEVICE*windows;}; struct Resource{Device*owner_device;AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE*presentation;};
static Device*CastDevice(uintptr_t h){return (Device*)h;} static Resource*CastResource(uintptr_t h){return (Resource*)h;}
static void AgxD3d10WindowsDiagnostic(const char*,HRESULT,const UINT*,UINT){} static void AdmissionUmdDiagnostic(const char*,HRESULT,const UINT*,UINT){}
static std::vector<char> order; static DXGIDDICB_PRESENT sent; static uint64_t settled; static HRESULT flush=S_OK; static int settle=1;
static HRESULT flush_for_present(AGX_D3D10_WINDOWS_DEVICE*,AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE*const*,UINT){order.push_back('f');return flush;}
static int AdmissionUmdGpuvaPresentDestination(ADMISSION_UMD_DEVICE*,uint64_t t){order.push_back('d');settled=t;return settle;}
static HRESULT AdmissionUmdSubmitPresent(ADMISSION_UMD_DEVICE*Device,ADMISSION_UMD_RESOURCE*Source,const ADMISSION_UMD_RESOURCE*Destination,void*DxgiContext){
  DXGIDDICB_PRESENT present;
@@FILL@@
  sent=present;order.push_back('p');return S_OK;}
static HRESULT AdmissionUmdPresentsEnd(ADMISSION_UMD_DEVICE*d,void*c){assert(c==d->KernelContext);order.push_back('e');return S_OK;}
static void AgxWin32AsahiResourceRelease(void**){} static void AdmissionUmdSetError(ADMISSION_UMD_DEVICE*,HRESULT){} static HRESULT collect_presentations(AGX_D3D10_WINDOWS_DEVICE*){return S_OK;}
static HRESULT AdmissionUmdReleaseRuntimeResource(D3D10DDI_HDEVICE,D3D10DDI_HRESOURCE){order.push_back('r');return S_OK;}
@@WINSYS@@
static HRESULT AgxD3d10WindowsPresentationSubmit(AGX_D3D10_WINDOWS_DEVICE*d,AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE*r,void*c){order.push_back('s');return AdmissionUmdSubmitPresent(&d->Runtime,&r->Resource,nullptr,c);}
static HRESULT Present(DXGI_DDI_ARG_PRESENT*pPresentData){
@@PRESENT@@
}
int main(int,char**argv){
 const bool on=!strcmp(argv[1],"on");Adapter ad{};ad.Runtime.DeviceInfo.Features=on?AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL:~AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL;
 int k,c;AGX_D3D10_WINDOWS_DEVICE wd{AgxD3d10DeviceReady,&ad,{&k}},we=wd;Device d{&wd},e{&we};
 AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE pb{&wd,{7,501},{{71}}},pw{&wd,{7,601},{{81}}},pf{&we,{7,701},{{91}}};
 Resource b{&d,&pb},w{&d,&pw},plain{&d,nullptr},foreign{&e,&pf};
 Resource*to[]={nullptr,&w,&plain,&foreign,&b};
 for(UINT flags=0;flags<4;++flags)for(int interval=0;interval<3;++interval)for(UINT ss=0;ss<2;++ss)for(UINT ds=0;ds<2;++ds)for(auto*t:to){
  order.clear();sent={};settled=0;
  DXGI_DDI_ARG_PRESENT a={(uintptr_t)&d,(uintptr_t)&b,ss,(uintptr_t)t,ds,&c,{flags},interval};
  const HRESULT hr=Present(&a);const bool shape=(flags==1||flags==2)&&interval<2&&!ss;
  if(shape&&!t){assert(hr==S_OK&&order==std::vector<char>({'s','p'})&&sent.hSrcAllocation==501&&!sent.hDstAllocation&&sent.pDXGIContext==&c&&sent.hContext==&k);continue;}
  if(on&&shape&&t==&w&&flags==1&&!ds){
   assert(hr==S_OK&&order==std::vector<char>({'f','d','p'})&&settled==81&&sent.hSrcAllocation==501&&sent.hDstAllocation==601&&sent.pDXGIContext==&c&&sent.hContext==&k);continue;}
  assert(hr==E_INVALIDARG&&order.empty());}
 if(on){DXGI_DDI_ARG_PRESENT a={(uintptr_t)&d,(uintptr_t)&b,0,(uintptr_t)&w,0,&c,{1},0};
  order.clear();settle=0;assert(Present(&a)==E_FAIL&&order==std::vector<char>({'f','d'}));settle=1;
  order.clear();flush=E_FAIL;assert(Present(&a)==E_FAIL&&order==std::vector<char>({'f'}));}
 assert(Present(nullptr)==E_INVALIDARG);
 /* the kernel copies between two of them: the first release after a present with a destination waits, the next need not */
 {settle=1;flush=S_OK;auto gone=[&](AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE r){auto*p=&r;order.clear();assert(AgxD3d10WindowsPresentationDestroy(&wd,&p)==S_OK&&!p);return order;};
  using O=std::vector<char>;(void)gone(pb);assert(gone(pb)==O({'r'}));
  DXGI_DDI_ARG_PRESENT a={(uintptr_t)&d,(uintptr_t)&b,0,(uintptr_t)&w,0,&c,{1},0};(void)Present(&a);
  assert(gone(pb)==(on?O({'e','r'}):O({'r'}))&&gone(pw)==O({'r'}));
  a.hDstResource=0;assert(Present(&a)==S_OK&&gone(pb)==O({'r'}));}
 return 0;}
'''


class GdiPresentDestination(unittest.TestCase):
    def check(self, runs):
        for run in runs:
            self.assertEqual(run.returncode, 0, f'{run.args[1]}: {run.stderr[-3000:]}')

    def test_d3d12_and_the_bridge(self):
        shim = ingress.SHIM.replace('//DEVICE_ERROR', ingress.device_error()).replace(
            '//HEAP_RANGE_TYPES', ingress.heap_ranges.types(ingress.DDI.read_text()))
        shim = once(shim, 'UINT64 value=0;HRESULT result=S_OK;', 'UINT64 value=0;HRESULT result=S_OK;ADMISSION_UMD_DEVICE Runtime={};void*Context=this;struct AGX_D3D12_BLT*Blts=nullptr;')
        shim = once(shim, 'struct AGX_D3D12_OWNER{', 'struct ADMISSION_UMD_DEVICE{struct{struct{UINT Features;}Info;}Screen;const D3DDDI_DEVICECALLBACKS*KernelCallbacks;struct{HANDLE handle;}RuntimeDevice;};\nstruct AGX_D3D12_OWNER{')
        shim = once(shim, 'HRESULT(*pfnWaitForSynchronizationObjectFromGpuCb)(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*);};', 'HRESULT(*pfnWaitForSynchronizationObjectFromGpuCb)(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*);HRESULT(*pfnSignalSynchronizationObjectFromGpu2Cb)(HANDLE,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2*);};')
        shim = once(shim, 'struct D3DDDI_DEVICECALLBACKS{', '''struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2{UINT ObjectCount;const D3DKMT_HANDLE*ObjectHandleArray;UINT BroadcastContextCount;const HANDLE*BroadcastContextArray;const UINT64*MonitoredFenceValueArray;};
static HRESULT k_signal2(HANDLE d,const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2*s){assert(d==RT&&s->ObjectCount==1&&s->BroadcastContextCount==1);put(*s->BroadcastContextArray,{1,*s->ObjectHandleArray,*s->MonitoredFenceValueArray,0});return S_OK;}
struct D3DDDI_DEVICECALLBACKS{''')
        shim = once(shim, 'k_wait_cpu,k_wait};', 'k_wait_cpu,k_wait,k_signal2};')
        shim = once(shim, 'static void AgxD3d12OwnerPresentsEnd(AGX_D3D12_OWNER*,void*,HANDLE){}', 'static void AgxD3d12OwnerPresentsEnd(AGX_D3D12_OWNER*,void*,HANDLE);')
        shim = once(shim, 'volatile LONG worker_error,blt_presented;', 'volatile LONG worker_error,blt_presented,present_thread;')
        shim = once(shim, 'AGX_TILE_GEOMETRY*geometry;};', 'AGX_TILE_GEOMETRY*geometry;void*presentation;D3DKMT_HANDLE allocation;};')
        shim = once(shim, 'struct AgxD3d12Resource{AgxD3d12Heap*heap;};', 'struct AgxD3d12Resource{AgxD3d12Heap*heap;UINT format,width,height;UINT64 bytes;};')
        shim = once(shim, 'job_barrier_count,job_barrier_capacity;};', 'job_barrier_count,job_barrier_capacity;AgxD3d12Device*device;};')
        # the kernel takes the device lock for the bridge's signal; PreparePresent answers the source's allocation
        shim = once(shim, 'static HRESULT k_signal(HANDLE d,', 'static std::mutex device_lock;\nstatic HRESULT k_signal(HANDLE d,')
        shim = once(shim, 'if(s->hContext==refuse_signal)return E_FAIL;', 'std::unique_lock<std::mutex> entered(device_lock);if(s->hContext==refuse_signal)return E_FAIL;')
        shim = once(shim, 'void*record,UINT*){put(', 'void*record,UINT*a){*a=501;put(')
        helpers = ingress.MAIN[:ingress.MAIN.index('int main(')]
        helpers += 'static size_t gpu_count(){std::lock_guard<std::mutex> l(big);return gpu.size();}\n'
        winsys = (WINSYS / 'agx_d3d12_windows.cpp').read_text().replace('\r\n', '\n')
        at = winsys.index('struct AGX_D3D12_BLT {\n')
        blts = winsys[at:winsys.index('\n};\n', at) + 4] + winsys[winsys.index('static bool blt_note('):winsys.index('extern "C" HRESULT AgxD3d12OwnerPresentDestination(')]
        release = function(ingress.DDI, 'static void ReleaseHeap(')
        release = release[:release.index('    if (heap->stub) {')] + '#endif\n}\n'
        source = (shim + D3D12_TYPES.replace('@@BIT@@', BIT) + ingress.bridge() +
                  re.search(r'#define ADMISSION_UMD_PRESENT_END_MS .*\n', (UMD / 'umd_internal.h').read_text()).group(0) +
                  function(UMD / 'umd_gpuva_windows.c', 'HRESULT AdmissionUmdPresentsEnd(') +
                  function(WINSYS / 'agx_d3d12_windows.cpp', 'extern "C" BOOL AgxD3d12OwnerGdiAccel(') +
                  blts.replace('extern "C" void AgxD3d12OwnerPresentsEnd', 'static void AgxD3d12OwnerPresentsEnd') +
                  function(WINSYS / 'agx_d3d12_windows.cpp', 'extern "C" HRESULT AgxD3d12OwnerPresentDestination(') +
                  release +
                  function(ingress.DDI, 'static VOID APIENTRY Present(') + helpers + D3D12_MAIN)
        self.check(build_and_run(source, 'on', 'off', include=('-I', str(ingress.D3D12))))

    def test_d3d10_and_11(self):
        script = (AGX / 'mesa/scripts/build-native-asahi-state.py').read_text()
        start = script.index('   if (!pPresentData || pPresentData->SrcSubResourceIndex != 0 ||')
        present = script[start:script.index("''')", start)]
        submit = function(UMD / 'umd.c', 'HRESULT AdmissionUmdSubmitPresent(ADMISSION_UMD_DEVICE *Device,\n                                         ADM')
        fill = submit[submit.index('  ZeroMemory(&present, sizeof(present));'):submit.index('#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)')]
        winsys = WINSYS / 'agx_d3d10_windows.cpp'
        source = (D3D10.replace('@@BIT@@', BIT).replace('@@FILL@@', fill).replace('@@PRESENT@@', present)
                  .replace('@@WINSYS@@', function(winsys, 'BOOL AgxD3d10WindowsKernelGdiAccel(') +
                           function(winsys, 'HRESULT AgxD3d10WindowsPresentationDestroy(') + function(winsys, 'HRESULT AgxD3d10WindowsPresentationSubmitTo(')))
        self.check(build_and_run(source, 'on', 'off'))

    def test_a_destination_without_a_mapping_is_refused(self):
        source = r'''
#include <cassert>
#include <cstdint>
struct ADMISSION_UMD_DEVICE{int ScreenBufferLock;}; static int held,restored;
static void AcquireSRWLockShared(int*){++held;} static void ReleaseSRWLockShared(int*){--held;}
static int*find_slot(ADMISSION_UMD_DEVICE*,uint64_t t){static int s;assert(held==1);return t==81?&s:nullptr;}
static int answer=1; static int restore_residency(ADMISSION_UMD_DEVICE*,uint64_t t){assert(!held&&t==81);++restored;return answer;}
''' + function(UMD / 'umd_gpuva_windows.c', 'int AdmissionUmdGpuvaPresentDestination(') + r'''
int main(){ADMISSION_UMD_DEVICE d{};assert(!AdmissionUmdGpuvaPresentDestination(&d,0)&&!restored);
 assert(AdmissionUmdGpuvaPresentDestination(&d,81)&&restored==1);answer=0;assert(!AdmissionUmdGpuvaPresentDestination(&d,81)&&!held);}
'''
        self.check(build_and_run(source, 'x'))

    def test_the_bit_is_the_effective_switch(self):
        text = (AGX / 'render-admission/src/lifecycle.c').read_text().replace('\r\n', '\n')
        self.assertEqual(text.count('AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL'), 1)
        self.assertIn('    if (context->GdiAccel)\n      info->Features |= AGX_WIN32_DEVICE_FEATURE_GDI_ACCEL;', text)


if __name__ == '__main__':
    unittest.main()
