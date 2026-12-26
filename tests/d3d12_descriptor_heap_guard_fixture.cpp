#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
using BOOL=bool; using VOID=void; using UINT=unsigned; using UINT64=uint64_t; using SIZE_T=size_t; using BYTE=unsigned char; using HRESULT=int; using D3D12DDI_DESCRIPTOR_HEAP_TYPE=unsigned;
#define APIENTRY
#define APPLE_AGX_D3D12_NATIVE_OWNER
#define SUCCEEDED(x) ((x)>=0)
#define FAILED(x) ((x)<0)
#define ARRAYSIZE(x) (sizeof(x)/sizeof((x)[0]))
constexpr int S_OK=0,E_INVALIDARG=-1,E_OUTOFMEMORY=-2;
constexpr UINT MEM_COMMIT=1,MEM_RESERVE=2,MEM_RELEASE=4,PAGE_READWRITE=1;
constexpr UINT D3D12DDI_DESCRIPTOR_HEAP_TYPE_NUM_TYPES=4,D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV=0,D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER=1;
constexpr UINT D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE=2,D3D12DDI_MEMORY_POOL_L0=0,D3D12DDI_CPU_PAGE_PROPERTY_WRITE_COMBINE=1;
constexpr UINT64 kHeapPage=65536;
constexpr UINT kCbvSrvUavDescriptorBytes=160,kHeapFormOffset=64;
using LONG=int32_t;struct AgxD3d12Heap {unsigned allocation;void *native,*cpu; BYTE *mirror; UINT64 bytes,gpuva,descriptor_bytes;struct AgxD3d12HeapReach *reach;struct AgxD3d12HeapBlocks *blocks;};
struct AgxD3d12DescriptorHeap {AgxD3d12Heap memory;void *cpu;UINT64 gpuva;UINT type,descriptors;};
struct AGX_D3D12_OWNER {};
struct AgxD3d12Device {AGX_D3D12_OWNER *owner;int heap_lock;AgxD3d12Heap *mirrored[64];UINT mirrored_count;};
struct AgxD3d12HeapReach {AgxD3d12Device *device;void *reads,*writes;unsigned *read_slots,*write_slots,*compressed;};
constexpr UINT HEAP_ZERO_MEMORY=8;static int reaches;static bool fail_reach;
static int GetProcessHeap(){return 0;}
static void *HeapAlloc(int,UINT,SIZE_T n){if(fail_reach)return nullptr;++reaches;return calloc(1,n);}
static void HeapFree(int,UINT,void *p){--reaches;free(p);}
static bool direct;static bool DirectHeaps(){return direct;}
static bool traced;static BOOL AdmissionUmdMeasureEnabled(){return traced;}
static LONG InterlockedOr(volatile LONG *p,LONG v){return __atomic_fetch_or(p,v,__ATOMIC_SEQ_CST);}
static LONG InterlockedIncrement(volatile LONG *p){return __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST);}
#include "agx_d3d12_heap_blocks.h"
struct D3D12DDI_HDEVICE {AgxD3d12Device *p;};
struct D3D12DDI_HDESCRIPTORHEAP {void *pDrvPrivate;};
struct D3D12DDI_HHEAP {AgxD3d12Heap *p;};
struct D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 {UINT Type,NumDescriptors,Flags;};
struct D3D12DDIARG_CREATEHEAP_0001 {UINT64 ByteSize,Alignment;UINT MemoryPool,CPUPageProperty;};
struct AgxD3d12HeapForm {BYTE texture[24],pbe[24],counter[24],rest[24];};
static AgxD3d12HeapForm *HeapFormOf(void *p){return reinterpret_cast<AgxD3d12HeapForm *>(static_cast<BYTE *>(p)+64);}
static UINT DescriptorBytes(UINT t){return t==0?160:t==1?128:64;}
static AgxD3d12Device *DeviceOf(D3D12DDI_HDEVICE h){return h.p;}
static bool private_map=false; static unsigned shadow_allocations;
static BOOL AgxD3d12OwnerCpuMapIsPrivate(AGX_D3D12_OWNER *, const void *) {return private_map;}
static const char *option=""; static bool fail_map=false,fail_shadow=false;static UINT64 allocated;
static UINT GetEnvironmentVariableA(const char *,char *v,SIZE_T n){size_t len=strlen(option);if(len<n)memcpy(v,option,len+1);return UINT(len);}
static void *VirtualAlloc(void *,SIZE_T n,UINT,UINT){++shadow_allocations;return fail_shadow?nullptr:calloc(1,n);}
static void VirtualFree(void *p,UINT,UINT){free(p);}
static HRESULT CreateHeap(AgxD3d12Device *,const D3D12DDIARG_CREATEHEAP_0001 &a,AgxD3d12Heap *h){
 memset(h,0,sizeof(*h));h->bytes=(a.ByteSize+65535)&~UINT64(65535);allocated=h->bytes;h->cpu=malloc(h->bytes);memset(h->cpu,0xa5,h->bytes);h->native=h->cpu;h->allocation=1;h->gpuva=0x1234000000ull;return S_OK;}
static HRESULT MapHeap(D3D12DDI_HDEVICE,D3D12DDI_HHEAP h,void **p){if(fail_map)return E_OUTOFMEMORY;*p=h.p->cpu;return S_OK;}
static void ReleaseHeap(AgxD3d12Device *,AgxD3d12Heap *h){free(h->native);memset(h,0,sizeof(*h));}
static void AcquireSRWLockExclusive(int *){} static void ReleaseSRWLockExclusive(int *){}
static void AgxD3d12NullTextureDescriptor(void *p){memset(p,0x11,24);}
static void AgxD3d12NullPbeDescriptor(void *p){memset(p,0x22,24);}
static UINT created[7],destroyed[7],grown[4];static int creations,destructions,growths;
static void AdmissionUmdDiagnostic(const char *stage,HRESULT,const UINT *v,UINT n){
 if(!strcmp(stage,"measure-d3d12-descriptor-heap")){assert(n==7);memcpy(created,v,sizeof(created));++creations;}
 if(!strcmp(stage,"measure-d3d12-descriptor-heap-destroy")){assert(n==7);memcpy(destroyed,v,sizeof(destroyed));++destructions;}
 if(!strcmp(stage,"measure-d3d12-descriptor-heap-blocks")){assert(n==4);memcpy(grown,v,sizeof(grown));++growths;}}
static UINT64 PsoClock(){return 0;} static UINT PsoMicroseconds(UINT64,UINT64){return 7;}
struct AGX_D3D12_BUFFER {void *Resource;};static AGX_D3D12_BUFFER HeapBuffer(const AgxD3d12Heap *h){return {h->native};}
static void *labelled;static void AgxD3d12OwnerLabelDescriptorHeap(AGX_D3D12_OWNER *,const AGX_D3D12_BUFFER *b){assert(b->Resource);labelled=b->Resource;}
/* CREATE */
/* The receipt that decides whether a heap should back only its written blocks: a block counts once, a copy counts
 * every block it crosses, null views do not count as filled, and nothing is counted without the trace. */
static void test_blocks(){
 private_map=direct=false;option="";
 for(bool on: {false,true}){
  traced=on;growths=0;AgxD3d12Device d={};AgxD3d12DescriptorHeap h={};D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 a={0,2048*40+1,3};
  assert(CreateDescriptorHeap({&d},&a,{&h})==S_OK);assert(!!h.memory.blocks==on && !growths);
  auto at=[&](UINT i){return static_cast<BYTE *>(h.cpu)+SIZE_T(i)*160;};
  MirrorHeapForms(&h.memory,at(0),1);MirrorHeapForms(&h.memory,at(2047),1);assert(growths==on);  /* 1 block, null */
  AgxD3d12NullTextureDescriptor(HeapFormOf(at(1))->texture);MirrorHeapForms(&h.memory,at(1),1);     /* a null view */
  MirrorHeapForms(&h.memory,at(2048*3-1),2048+2);                                                   /* blocks 2, 3, 4 */
  if(on)assert(growths==2 && grown[1]==41 && grown[2]==4 && grown[3]==0);
  HeapFormOf(at(2048*3))->pbe[5]=1;MirrorHeapForms(&h.memory,at(2048*3-1),2);                       /* fills 3, not 2 */
  HeapFormOf(at(2048*40))->texture[23]=1;MirrorHeapForms(&h.memory,at(2048*40),1);                  /* the last, short one */
  DestroyDescriptorHeap({&d},{&h});
  assert(destroyed[4]==(on?41u:0u) && destroyed[5]==(on?5u:0u) && destroyed[6]==(on?2u:0u) && !reaches && growths==(on?2:0));
 }
 /* a creation that fails after the count was made frees it */
 AgxD3d12Device d={};d.mirrored_count=64;AgxD3d12DescriptorHeap h={};D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 a={0,10,3};
 assert(CreateDescriptorHeap({&d},&a,{&h})==E_OUTOFMEMORY && !reaches);
 traced=false;creations=destructions=0;
}
int main(){
 test_blocks();
 for(bool tier3: {false,true}) for(bool cached: {false,true}) for(UINT type: {0u,1u,2u}) for(UINT count: {1u,409u,2048u,131072u}) for(UINT flags: {0u,1u,2u,3u}) for(const char *env: {"","0","1","11"}){
  direct=tier3;private_map=cached;shadow_allocations=0;option=env;AgxD3d12Device d={};AgxD3d12DescriptorHeap h={};D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 a={type,count,flags};
  assert(CreateDescriptorHeap({&d},&a,{&h})==S_OK);UINT64 logical=UINT64(count)*DescriptorBytes(type);
  bool visible=(flags & D3D12DDI_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)!=0;
  bool guard=visible && type<2 && !strcmp(env,"1");
  assert(h.descriptors==count);assert(!visible || labelled==h.memory.native);
  assert(static_cast<const BYTE *>(h.cpu)[0]==0); /* recycled BOs must start null */
  assert(shadow_allocations==unsigned(!visible || !cached));
  if(visible && cached) {assert(h.cpu==h.memory.native && !h.memory.mirror && d.mirrored_count==UINT(tier3 && type==0));}
  /* tier 3: the heap is found by a descriptor write exactly once, its walk freed with it */
  assert(reaches==int(visible && tier3 && type==0));if(visible && type==0 && (tier3 || !cached))assert(d.mirrored_count==1 && d.mirrored[0]==&h.memory);
  if(visible){if(!guard)assert(DescriptorHeapBytes(&h.memory)==h.memory.bytes);assert(allocated==((logical+65535)&~UINT64(65535))+(guard?65536:0));
   if(guard){assert(DescriptorHeapBytes(&h.memory)==logical);assert(h.memory.bytes-logical>=65536);
    const BYTE *gpu=h.memory.mirror ? h.memory.mirror : static_cast<const BYTE *>(h.cpu);assert(gpu);
    for(UINT64 at=logical;at+DescriptorBytes(type)<=h.memory.bytes;at+=DescriptorBytes(type)){
     for(UINT j=0;j<DescriptorBytes(type);++j){BYTE expected=type==0 && j>=64 && j<88?0x11:type==0 && j>=88 && j<136?0x22:0;assert(gpu[at+j]==expected);}
    }
   }
  }
  if(visible && type==0 && !cached){
   /* the shadow's pages stay untouched; the GPU reads the null texture in every slot of a recycled buffer */
   const BYTE *cpu=static_cast<const BYTE *>(h.cpu),*gpu=h.memory.mirror;const UINT64 end=guard?logical:h.memory.bytes;
   for(UINT64 at=0;at<end;++at){assert(!cpu[at]);const UINT64 j=at%160;assert(gpu[at]==(at<logical && j>=64 && j<88?0x11:0));}
   /* a slot nobody wrote, published by a copy, is null for the GPU as well, never address zero */
   memset(h.memory.mirror,0x77,160);MirrorHeapForms(&h.memory,h.cpu,1);
   for(UINT j=64;j<160;++j)assert(gpu[j]==(j<88?0x11:0));
  }
  assert(created[1]==count && created[3]==UINT(visible) && created[4]==UINT(((visible?h.memory.bytes:logical)+1023)>>10) && created[5]==UINT(h.memory.mirror?h.memory.bytes>>10:0) && created[6]==7);
  if(visible && type==0) {
   auto *form=HeapFormOf(h.cpu);memset(form,0x53,sizeof(*form));
   MirrorHeapForms(&h.memory,h.cpu,1);
   const BYTE *gpu=h.memory.mirror ? h.memory.mirror : static_cast<const BYTE *>(h.cpu);
   for(UINT j=0;j<sizeof(*form);++j) assert(gpu[kHeapFormOffset+j]==0x53);
  }
  const UINT kib=created[4],shadow=created[5];DestroyDescriptorHeap({&d},{&h});assert(destroyed[0]==type && destroyed[1]==count && destroyed[2]==kib && destroyed[3]==shadow && creations==destructions);assert(!h.cpu && !h.memory.native && !d.mirrored_count && !reaches);
 }
 private_map=false;fail_map=fail_shadow=false;
 for(bool tier3: {false,true}) for(bool cached: {false,true}) {if(cached && !tier3)continue;direct=tier3;private_map=cached;option="1";AgxD3d12Device d={};d.mirrored_count=64;AgxD3d12DescriptorHeap h={};D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 a={0,10,3};assert(CreateDescriptorHeap({&d},&a,{&h})==E_OUTOFMEMORY);assert(!h.cpu && !h.gpuva && !h.memory.native && !reaches);}
 direct=true;fail_reach=true;for(bool cached: {false,true}) {private_map=cached;AgxD3d12Device d={};AgxD3d12DescriptorHeap h={};D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 a={0,10,3};assert(CreateDescriptorHeap({&d},&a,{&h})==E_OUTOFMEMORY);assert(!h.cpu && !h.gpuva && !h.memory.native && !d.mirrored_count && !reaches);}
 fail_reach=private_map=direct=false;
 for(bool map: {false,true}) {option="1";fail_map=map;fail_shadow=!map;AgxD3d12Device d={};AgxD3d12DescriptorHeap h={};D3D12DDIARG_CREATE_DESCRIPTOR_HEAP_0001 a={0,10,3};assert(CreateDescriptorHeap({&d},&a,{&h})==E_OUTOFMEMORY);assert(!h.cpu && !h.gpuva && !h.memory.native);}
}
