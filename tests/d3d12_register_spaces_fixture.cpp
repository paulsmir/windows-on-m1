#include <cassert>
#include <cstdint>
#include <climits>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <initializer_list>
#include "dxbc_bindings.h"
using UINT=uint32_t; using UINT64=uint64_t; using BYTE=unsigned char;
static constexpr UINT kAnyStage=~0u,kRootArguments=64,kCbSlots=14,kSrvSlots=128,kUavSlots=8,kSamplerSlots=16;
/* C47: heap ranges (production: 128-byte CBV/SRV/UAV descriptors) */
static constexpr UINT kHeapRanges=64,kCbvSrvUavDescriptorBytes=64;
enum {D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE=0,D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS=1,
 D3D12DDI_ROOT_PARAMETER_TYPE_CBV=2,D3D12DDI_ROOT_PARAMETER_TYPE_SRV=3,D3D12DDI_ROOT_PARAMETER_TYPE_UAV=4};
enum {D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV=0,D3D12DDI_DESCRIPTOR_RANGE_TYPE_UAV=1,
 D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV=2,D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER=3};
enum {D3D12DDI_SHADER_VISIBILITY_ALL=0,D3D12DDI_SHADER_VISIBILITY_VERTEX=1,D3D12DDI_SHADER_VISIBILITY_HULL=2,D3D12DDI_SHADER_VISIBILITY_DOMAIN=3,D3D12DDI_SHADER_VISIBILITY_GEOMETRY=4,D3D12DDI_SHADER_VISIBILITY_PIXEL=5};
enum {D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV=0,D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER=1};
struct AgxD3d12Heap {void *cpu; UINT64 bytes; UINT64 descriptor_bytes;};
struct AgxD3d12Descriptor {BYTE bytes[64];};
struct AgxD3d12SamplerDescriptor {BYTE bytes[32];};
struct D3D12DDI_STATIC_SAMPLER {UINT ShaderVisibility,RegisterSpace,ShaderRegister;};
struct AgxD3d12Range {UINT type,count,base_register,space,offset;};
struct AgxD3d12RootParameter {UINT type,shader_register,space,offset,dwords,visibility,first_range,ranges;};
struct AgxD3d12RootSignature {UINT parameters,static_samplers; AgxD3d12RootParameter parameter[3];};
struct FakePso {struct {dxbc_binding_map Bindings;} compute;
 struct {dxbc_binding_map VsBindings,PsBindings,GsBindings,HsBindings,DsBindings;} graphics; UINT vs_dwords=1,ps_dwords=1,gs_dwords=0,hs_dwords=0,ds_dwords=0;};
static bool direct_heaps;static bool DirectHeaps() {return direct_heaps;}
/* PRODUCTION_HEAP_RANGE_TYPES */
struct AgxD3d12CommandList {void *device; FakePso *pso; AgxD3d12Heap *direct_heap,*direct_sampler_heap;
 AgxD3d12HeapRanges **heap_ranges; UINT heap_range_count,heap_range_capacity;};
struct AgxD3d12Dispatch {
 AgxD3d12Heap *uav_heap[8]={},*cb_heap[14]={},*srv_heap[128]={};
 AgxD3d12Heap *descriptors=nullptr; UINT heap_first[64]={}, heap_count[64]={}, heap_ranges=0; /* C47 */
 AgxD3d12Heap *sampler_descriptors=nullptr; UINT64 heap_sampler_mask=0;
 AgxD3d12HeapRanges *more_ranges=nullptr;
 UINT64 uav_offset[8]={},cb_offset[14]={},srv_offset[128]={};
 UINT cb_constants[14]={},cb_count[14]={},root_dwords[64]={};
 const AgxD3d12Descriptor *uav_descriptor[8]={},*cb_descriptor[14]={},*srv_descriptor[128]={};
 const AgxD3d12SamplerDescriptor *sampler[16]={};
 const D3D12DDI_STATIC_SAMPLER *static_sampler[16]={};
};
static AgxD3d12Heap heaps[3];
static AgxD3d12Heap *HeapAt(void *,UINT64 va,UINT64 *offset) { *offset=0;return va>=1&&va<=3 ? &heaps[va-1] : nullptr; }
static AgxD3d12Range *RangesOf(const AgxD3d12RootSignature *) {static AgxD3d12Range r[2];return r;}
static D3D12DDI_STATIC_SAMPLER *StaticSamplersOf(const AgxD3d12RootSignature *) {static D3D12DDI_STATIC_SAMPLER s[1];return s;}
static UINT DescriptorBytes(UINT type) {return type==D3D12DDI_DESCRIPTOR_HEAP_TYPE_SAMPLER ? 32 : 64;}
static UINT BindTable(AgxD3d12CommandList *,const AgxD3d12RootSignature *,const AgxD3d12RootParameter &,UINT64,AgxD3d12Dispatch *) {return 0;}
static const decltype(FakePso::compute) &RecordCompute(const FakePso *p) {return p->compute;}
static const decltype(FakePso::graphics) &RecordGraphics(const FakePso *p) {return p->graphics;}
static UINT allocations_left=~0u,live_allocations;
#define HEAP_ZERO_MEMORY 8u
static void *GetProcessHeap() {return nullptr;}
static void *HeapAlloc(void *,UINT,size_t n) {if(!allocations_left)return nullptr;--allocations_left;++live_allocations;return calloc(1,n);}
static void *HeapReAlloc(void *,UINT,void *p,size_t n) {if(!allocations_left)return nullptr;--allocations_left;return realloc(p,n);}
static void HeapFree(void *,UINT,void *p) {--live_allocations;free(p);}
/* PRODUCTION_HEAP_RANGES */
/* PRODUCTION_ROOT_RESOLUTION */

static void root_descriptors(bool missing) {
 FakePso pso={}; pso.compute.Bindings.active=1;pso.compute.Bindings.count=3;
 pso.compute.Bindings.bindings[0]={DXBC_BINDING_UAV,0,1,0,0};
 pso.compute.Bindings.bindings[1]={DXBC_BINDING_UAV,1,2,0,1};
 pso.compute.Bindings.bindings[2]={DXBC_BINDING_CBV,0,3,0,0};
 AgxD3d12CommandList list={nullptr,&pso}; AgxD3d12RootSignature root={};root.parameters=3;
 root.parameter[0].type=D3D12DDI_ROOT_PARAMETER_TYPE_UAV;root.parameter[0].space=1;
 root.parameter[1].type=D3D12DDI_ROOT_PARAMETER_TYPE_UAV;root.parameter[1].space=missing ? 1 : 2;
 root.parameter[2].type=D3D12DDI_ROOT_PARAMETER_TYPE_CBV;root.parameter[2].space=3;
 UINT64 va[64]={1,2,3};UINT words[64]={};AgxD3d12Dispatch out={};
 UINT result=ResolveRoot(&list,&root,va,words,kAnyStage,&out);
 if(missing) {assert(result);return;}
 assert(!result && out.uav_heap[0]==&heaps[0] && out.uav_heap[1]==&heaps[1] && out.cb_heap[0]==&heaps[2]);
}

/* Exercise the actual extracted resolver: table delta arithmetic must not
 * alias a sparse logical register, visibility must isolate stage namespaces,
 * and ambiguous matches must refuse rather than pick the first source. What
 * the application never set or released, and a table entry past its heap, is
 * an unbound slot: D3D12 requires only what the shader reads at run time. */
static void extended(const char *mode) {
 FakePso pso={}; AgxD3d12CommandList list={nullptr,&pso}; AgxD3d12RootSignature root={};
 UINT64 va[64]={1,2,3}; UINT words[64]={}; AgxD3d12Dispatch out={};
 BYTE memory[256]={}; heaps[0].cpu=memory; heaps[0].bytes=sizeof(memory);
 auto &map=pso.graphics.PsBindings; map.active=1; map.count=1;
 if(!std::strcmp(mode,"table")) {
  root.parameters=1; root.parameter[0].type=D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  root.parameter[0].ranges=1; root.parameter[0].visibility=D3D12DDI_SHADER_VISIBILITY_PIXEL;
  map.bindings[0]={DXBC_BINDING_SRV,71,33,UINT_MAX-1,7};
  RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,4,UINT_MAX-3,33,1};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.srv_descriptor[7]==reinterpret_cast<AgxD3d12Descriptor*>(memory+192));
  RangesOf(&root)[0].count=2;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  RangesOf(&root)[0].count=4; RangesOf(&root)[0].offset=UINT_MAX;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  RangesOf(&root)[0].offset=2; out=AgxD3d12Dispatch{};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out) && !out.srv_descriptor[7]);
  RangesOf(&root)[0].offset=1;
  for(UINT64 gone:{0,9}) { UINT64 none[64]={gone}; out=AgxD3d12Dispatch{}; /* never set, released */
   assert(!ResolveRoot(&list,&root,none,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out) && !out.srv_descriptor[7]); }
  RangesOf(&root)[0].offset=1; RangesOf(&root)[0].count=UINT_MAX;
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  RangesOf(&root)[0].space=34;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
 } else if(!std::strcmp(mode,"sampler")) {
  root.static_samplers=1; map.bindings[0]={DXBC_BINDING_SAMPLER,55,34,129,4};
  StaticSamplersOf(&root)[0]={D3D12DDI_SHADER_VISIBILITY_PIXEL,34,129};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.static_sampler[4]==StaticSamplersOf(&root));
  StaticSamplersOf(&root)[0].RegisterSpace=35;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  StaticSamplersOf(&root)[0].RegisterSpace=34;
  StaticSamplersOf(&root)[0].ShaderVisibility=D3D12DDI_SHADER_VISIBILITY_VERTEX;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  root.static_samplers=0; root.parameters=1;
  root.parameter[0].type=D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; root.parameter[0].ranges=1;
  RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,1,129,34,7};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.sampler[4]==reinterpret_cast<AgxD3d12SamplerDescriptor*>(memory+224));
  RangesOf(&root)[0].offset=8; out=AgxD3d12Dispatch{};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out) && !out.sampler[4]);
 } else if(!std::strcmp(mode,"constants")) {
  root.parameters=1; map.bindings[0]={DXBC_BINDING_CBV,55,34,129,4};
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS,129,34,61,3,D3D12DDI_SHADER_VISIBILITY_PIXEL,0,0};
  words[61]=17;words[62]=29;words[63]=37;
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.cb_constants[4]==62 && out.cb_count[4]==3 && out.root_dwords[63]==37);
  root.parameter[0].dwords=4;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  root.parameter[0].offset=UINT_MAX;root.parameter[0].dwords=1;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
 } else if(!std::strcmp(mode,"visibility")) {
  root.parameters=2; map.bindings[0]={DXBC_BINDING_UAV,55,34,129,4};
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_UAV,129,34,0,2,D3D12DDI_SHADER_VISIBILITY_VERTEX,0,0};
  root.parameter[1]={D3D12DDI_ROOT_PARAMETER_TYPE_UAV,129,34,2,2,D3D12DDI_SHADER_VISIBILITY_PIXEL,0,0};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.uav_heap[4]==&heaps[1]);
  pso.graphics.VsBindings=map; AgxD3d12Dispatch vs={};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_VERTEX,&vs));
  assert(vs.uav_heap[4]==&heaps[0]);
  root.parameter[1].visibility=D3D12DDI_SHADER_VISIBILITY_ALL;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_VERTEX,&vs));
 } else if(!std::strcmp(mode,"ambiguity")) {
  root.parameters=2;map.bindings[0]={DXBC_BINDING_UAV,55,34,129,4};
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_UAV,129,34,0,2,D3D12DDI_SHADER_VISIBILITY_ALL,0,0};
  root.parameter[1]=root.parameter[0];
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  root.parameters=1; map.count=2;map.bindings[1]={DXBC_BINDING_UAV,56,35,130,4};
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  map.bindings[1]={DXBC_BINDING_UAV,56,34,129,5};
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  map.count=1; map.bindings[0].slot=8;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  map.bindings[0]={DXBC_BINDING_SAMPLER,55,34,129,4};
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,1,D3D12DDI_SHADER_VISIBILITY_ALL,0,1};
  RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,1,129,34,0};
  root.static_samplers=1; StaticSamplersOf(&root)[0]={D3D12DDI_SHADER_VISIBILITY_ALL,34,129};
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  root.static_samplers=0; root.parameter[0].ranges=2;
  RangesOf(&root)[1]=RangesOf(&root)[0];
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  map.count=DXBC_BINDING_MAP_MAX+1;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
 } else if(!std::strcmp(mode,"unset")) {
  /* SM5.0 (identity) bindings: a root CBV the application never set (VA 0)
   * is not refused -- D3D12 requires only the arguments the shader reads
   * (EXP1835 PipelineStateCache) -- and neither is a released one */
  map.active=0; root.parameters=2;
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_CBV,0,0,0,2,D3D12DDI_SHADER_VISIBILITY_ALL,0,0};
  root.parameter[1]={D3D12DDI_ROOT_PARAMETER_TYPE_CBV,1,0,2,2,D3D12DDI_SHADER_VISIBILITY_ALL,0,0};
  UINT64 unset[64]={0,2};
  assert(!ResolveRoot(&list,&root,unset,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(!out.cb_heap[0] && out.cb_heap[1]==&heaps[1]);
  unset[0]=7;
  assert(!ResolveRoot(&list,&root,unset,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out) && !out.cb_heap[0]);
  /* the same root descriptors behind a namespace map */
  map.active=1; map.count=2; map.bindings[0]={DXBC_BINDING_CBV,0,0,0,0}; map.bindings[1]={DXBC_BINDING_CBV,1,0,1,1};
  for(UINT64 gone:{0,7}) { unset[0]=gone; out=AgxD3d12Dispatch{};
   assert(!ResolveRoot(&list,&root,unset,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out) && !out.cb_heap[0] && out.cb_heap[1]==&heaps[1]); }
  root.parameters=1; assert(ResolveRoot(&list,&root,unset,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out)); /* b1 has no parameter */
 } else if(!std::strcmp(mode,"heap")) {
  /* C47: a heap range resolves to the heap index of its first register's
   * table entry, shares no slot namespace with the slot SRVs, needs a table
   * covering it and refuses a second heap */
  BYTE big[1024]={}; heaps[0].cpu=big; heaps[0].bytes=sizeof(big); heaps[1].cpu=big; heaps[1].bytes=sizeof(big);
  root.parameters=2;
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,D3D12DDI_SHADER_VISIBILITY_PIXEL,0,1};
  root.parameter[1]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,D3D12DDI_SHADER_VISIBILITY_PIXEL,1,1};
  RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,UINT_MAX,0,1,5};
  RangesOf(&root)[1]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,9};
  map.count=2;
  map.bindings[0]={DXBC_BINDING_SRV,0,1,3,0,DXBC_BINDING_HEAP};
  map.bindings[1]={DXBC_BINDING_SRV,1,0,0,0,0};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.descriptors==&heaps[0] && out.heap_ranges==1 && out.heap_first[0]==8);
  assert(out.srv_descriptor[0]==reinterpret_cast<AgxD3d12Descriptor*>(big+9*64));
  // WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? Finite root ranges
  // must not demand residency for unrelated heap tail descriptors.
  assert(out.heap_count[0]==8); // unbounded root clipped to logical heap end
  RangesOf(&root)[0].count=5;
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.heap_first[0]==8 && out.heap_count[0]==2);
  RangesOf(&root)[0].count=UINT_MAX;
  map.count=3; map.bindings[2]={DXBC_BINDING_SRV,2,2,0,1,DXBC_BINDING_HEAP};
  root.parameters=3;
  root.parameter[2]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,D3D12DDI_SHADER_VISIBILITY_PIXEL,1,1};
  RangesOf(&root)[1].space=2;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out)==6); /* t0/space0 lost its table */
  RangesOf(&root)[1].space=0; map.count=2;
  root.parameters=2;
  /* a bindless table never set, released or starting past its heap has its own
   * reason (the call is dropped, the device stays); a misplaced one is an error */
  const auto range=[&](UINT64 at,UINT offset) { UINT64 set[64]={at,2}; RangesOf(&root)[0].offset=offset; out=AgxD3d12Dispatch{};
   const UINT reason=ResolveRoot(&list,&root,set,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out); RangesOf(&root)[0].offset=5; return reason; };
  assert(range(1,5)==0 && range(0,5)==kUnboundTable && range(9,5)==kUnboundTable);
  assert(range(1,12)==0 && out.heap_first[0]==15 && range(1,13)==kUnboundTable && range(1,4000)==kUnboundTable);
  heaps[0].cpu=nullptr; assert(range(1,5)==kUnboundTable); heaps[0].cpu=big;
  RangesOf(&root)[0].space=4;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out)); /* no table covers the range */
 } else if(!std::strcmp(mode,"direct")) {
  /* binding tier 3 and SM 6.6: a direct range is the whole current heap,
   * whatever the root signature says; a table into another heap, or no heap,
   * is refused, and so is every such range outside a tier 3 process */
  BYTE big[1024]={},samplers[512]={}; heaps[0].cpu=big; heaps[0].bytes=sizeof(big); heaps[1].cpu=samplers; heaps[1].bytes=sizeof(samplers);
  root.parameters=0; map.count=2;
  map.bindings[0]={DXBC_BINDING_SRV,UINT_MAX,UINT_MAX,UINT_MAX,1,DXBC_BINDING_HEAP|DXBC_BINDING_DIRECT};
  map.bindings[1]={DXBC_BINDING_SAMPLER,UINT_MAX,UINT_MAX,UINT_MAX,0,DXBC_BINDING_HEAP|DXBC_BINDING_DIRECT};
  list.direct_heap=&heaps[0]; list.direct_sampler_heap=&heaps[1];
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  direct_heaps=true;
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.descriptors==&heaps[0] && out.sampler_descriptors==&heaps[1] && out.heap_ranges==2 && out.heap_sampler_mask==1);
  assert(out.heap_first[1]==0 && out.heap_count[1]==16 && out.heap_first[0]==0 && out.heap_count[0]==16);
  /* a constant buffer table range reads its heap index */
  root.parameters=1;
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,D3D12DDI_SHADER_VISIBILITY_PIXEL,0,1};
  RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_CBV,UINT_MAX,0,1,5};
  map.bindings[1]={DXBC_BINDING_CBV,0,1,3,0,DXBC_BINDING_HEAP};
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.heap_first[0]==8 && out.heap_count[0]==8);
  list.direct_heap=&heaps[1];
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  list.direct_heap=nullptr; map.count=1;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  direct_heaps=false; map.bindings[0]=map.bindings[1]; list.direct_heap=&heaps[0];
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
 } else if(!std::strcmp(mode,"many")) {
  /* 40 samplers behind 260 SRVs, each a heap range of its own */
  static BYTE views[400*64],samplers[100*32];
  heaps[0].cpu=views; heaps[0].bytes=sizeof(views); heaps[1].cpu=samplers; heaps[1].bytes=sizeof(samplers);
  root.parameters=2;
  root.parameter[0]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,D3D12DDI_SHADER_VISIBILITY_PIXEL,0,1};
  root.parameter[1]={D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE,0,0,0,0,D3D12DDI_SHADER_VISIBILITY_PIXEL,1,1};
  RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,260,100,0,17};
  RangesOf(&root)[1]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SAMPLER,40,7,0,3};
  std::vector<dxbc_binding> all;
  for(UINT k=0;k<260;++k) all.push_back({DXBC_BINDING_SRV,k,0,100+k,k,DXBC_BINDING_HEAP});
  for(UINT k=0;k<40;++k) all.push_back({DXBC_BINDING_SAMPLER,k,0,7+39-k,260+k,DXBC_BINDING_HEAP});
  map.count=300; for(UINT k=0;k<DXBC_BINDING_MAP_MAX;++k) map.bindings[k]=all[k];
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out)==5); /* the rest of the map is missing */
  map.more=all.data()+DXBC_BINDING_MAP_MAX;
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&out));
  assert(out.heap_ranges==300 && out.more_ranges->count==236 && out.descriptors==&heaps[0] && out.sampler_descriptors==&heaps[1]);
  for(UINT k=0;k<300;++k) { const AgxD3d12HeapRange r=HeapRangeAt(out,k);
   assert(k<260 ? r.first==17+k && r.count==260-k && !r.sampler : r.first==3+299-k && r.count==k-259 && r.sampler);
   /* .y: where the shader's sampler map begins */
   if(k>=260) assert(out.more_ranges->row[k-64][kRangeLowestSampler]==3); }
  /* a second stage has rows of its own; both go with the list */
  AgxD3d12Dispatch second={}; RangesOf(&root)[0].offset=18;
  assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&second));
  assert(HeapRangeAt(second,200).first==218 && HeapRangeAt(out,200).first==217 && second.more_ranges->index==1);
  /* a shader of few ranges needs none, whatever the record held */
  map.count=64; assert(!ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&second));
  assert(second.heap_ranges==64 && !second.more_ranges && list.heap_range_count==2); map.count=300;
  for(UINT left=0;left<2;++left) { FreeHeapRanges(&list); assert(!live_allocations); allocations_left=left;
   assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&second)==11); allocations_left=~0u; }
  for(auto &b:all) if(b.slot==299) b.slot=DXBC_HEAP_RANGE_MAX;
  assert(ResolveRoot(&list,&root,va,words,D3D12DDI_SHADER_VISIBILITY_PIXEL,&second)==5);
  FreeHeapRanges(&list); assert(!live_allocations);
 } else {assert(!"unknown test mode");}
}
/* T5b step B2: the DXIL frontend's DXBC_BINDING_SRV_STATIC_FIRST map of
 * GravityMark's lighting kernel 806ee7b1bdb1944a (single-register t0..t6
 * and t17 first, then t7..t14 [8] and t15..t16 [2], each range contiguous)
 * bound by ONE descriptor table t0..t17: every register must land on its own
 * slot with the descriptor of its own table entry, whatever the slot order. */
static void static_first_table() {
 FakePso pso={}; AgxD3d12CommandList list={nullptr,&pso}; AgxD3d12RootSignature root={};
 UINT64 va[64]={1}; UINT words[64]={}; AgxD3d12Dispatch out={};
 static BYTE memory[18*64]={}; heaps[0].cpu=memory; heaps[0].bytes=sizeof(memory);
 auto &map=pso.compute.Bindings; map.active=1; map.count=0;
 static const UINT order[18]={0,1,2,3,4,5,6,17,7,8,9,10,11,12,13,14,15,16};
 for(UINT slot=0;slot<18;++slot) {
  const UINT reg=order[slot];
  const UINT id=reg>=7&&reg<=14 ? 7 : reg>=15&&reg<=16 ? 8 : reg==17 ? 9 : reg;
  map.bindings[map.count++]={DXBC_BINDING_SRV,id,0,reg,slot};
 }
 root.parameters=1; root.parameter[0].type=D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
 root.parameter[0].ranges=1; root.parameter[0].visibility=D3D12DDI_SHADER_VISIBILITY_ALL;
 RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,18,0,0,0};
 assert(!ResolveRoot(&list,&root,va,words,kAnyStage,&out));
 for(UINT slot=0;slot<18;++slot)
  assert(out.srv_descriptor[slot]==reinterpret_cast<AgxD3d12Descriptor*>(memory+64*order[slot]));
 /* the same map behind two tables that split the registers differently */
 root.parameter[0].ranges=2;
 RangesOf(&root)[0]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,7,0,0,0};
 RangesOf(&root)[1]={D3D12DDI_DESCRIPTOR_RANGE_TYPE_SRV,11,7,0,7};
 AgxD3d12Dispatch split={};
 assert(!ResolveRoot(&list,&root,va,words,kAnyStage,&split));
 for(UINT slot=0;slot<18;++slot) assert(split.srv_descriptor[slot]==out.srv_descriptor[slot]);
}

int main(int argc,char **argv) {
 if(argc==1 || !std::strcmp(argv[1],"missing")) root_descriptors(argc>1);
 else if(!std::strcmp(argv[1],"static-first")) static_first_table();
 else extended(argv[1]);
 puts("PASS static register spaces"); return 0;
}
