#include <vector>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdio>
using VOID=void;using UINT=unsigned;using UINT8=unsigned char;using UINT16=unsigned short;using UINT32=unsigned;using UINT64=unsigned long long;using BOOL=int;using HRESULT=int;
#define APIENTRY
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_NOTIMPL (-2)
#define FALSE 0
#define TRUE 1
struct D3D12DDI_HADAPTER {void *pDrvPrivate;};
/* PINNED_WDK */
// DEFINE_ENUM_FLAG_OPERATORS of the same header
inline D3D12DDI_COMMAND_QUEUE_FLAGS operator|(D3D12DDI_COMMAND_QUEUE_FLAGS a,D3D12DDI_COMMAND_QUEUE_FLAGS b){return D3D12DDI_COMMAND_QUEUE_FLAGS(unsigned(a)|unsigned(b));}
// Unrelated capability declarations are compile-only stubs; tested layout ABI
// declarations above are extracted unmodified from the pinned WDK.
using D3D12DDI_3DPIPELINELEVEL=int;
static const int kProfileLevel=1,D3D12DDI_SHADER_MIN_PRECISION_NONE=0;
struct D3D12DDI_3DPIPELINESUPPORT1_DATA_0081 {int HighestRuntimeSupportedFeatureLevel,MaximumDriverSupportedFeatureLevel;};
struct D3D12DDI_MEMORY_ARCHITECTURE_CAPS {int UMA,IOCoherent,CacheCoherent;};
struct D3D12DDI_SHADER_CAPS_0003 {int MinPrecision,Doubles,ShaderSpecifiedStencilRef,TypedUAVLoadAdditionalFormats,ROVs;};
struct D3D12DDI_SHADER_CAPS_0012 {int MinPrecision,Doubles,ShaderSpecifiedStencilRef,TypedUAVLoadAdditionalFormats,ROVs,WaveOps;UINT WaveLaneCountMin,WaveLaneCountMax,TotalLaneCount;};
struct D3D12DDI_SHADER_CAPS_0015 {int MinPrecision,DoubleOps,ShaderSpecifiedStencilRef,TypedUAVLoadAdditionalFormats,ROVs,WaveOps;UINT WaveLaneCountMin,WaveLaneCountMax,TotalLaneCount;int Int64Ops;};
#ifndef SUCCEEDED
#define SUCCEEDED(hr) ((hr)>=0)
#endif
struct AGX_WIN32_DEVICE_INFO {UINT CoresPerCluster,CoreMask;};
static struct {AGX_WIN32_DEVICE_INFO info;int info_valid;} adapter_object;
struct D3D12DDI_ARCHITECTURE_INFO_DATA {int TileBasedDeferredRenderer;};
struct D3D12DDI_GPUVA_CAPS_0004 {int MaxGPUVirtualAddressBitsPerResource;};
struct D3D12DDICAPS_HARDWARE_SCHEDULING_CAPS_0050 {UINT ComputeQueuesPer3DQueue;};
enum D3D12DDI_SHADER_MODEL {D3D12DDI_SHADER_MODEL_5_1_RELEASE_0011=0x50015,D3D12DDI_SHADER_MODEL_6_0_RELEASE_0011=0x60005,D3D12DDI_SHADER_MODEL_6_1_RELEASE_0033=0x60015,D3D12DDI_SHADER_MODEL_6_2_RELEASE_0042=0x60025,D3D12DDI_SHADER_MODEL_6_3_RELEASE_0054=0x60035,D3D12DDI_SHADER_MODEL_6_4_RELEASE_0062=0x60045,D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071=0x60055,D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082=0x60065};
struct D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 {UINT *pNumShaderModelsSupported;D3D12DDI_SHADER_MODEL *pShaderModelsSupported;};
static bool sm6=false;
static bool ShaderModel6Enabled(){return sm6;}
static int RovEnabled(){return 0;}
static int MinPrecisionCaps(){return D3D12DDI_SHADER_MIN_PRECISION_NONE;} /* M16 default */
static int ConservativeRasterEnabled(){return 0;}
static int SamplePositionsEnabled(){return 0;}
static int ProfileLevel(){return kProfileLevel;}
static int LayerViewportFromAnyShader(){return 1;}
static int Int64OpsEnabled(){return 1;}
static int StencilRefEnabled(){return 1;}
static int TiledEnabled(){return 0;}
static int TiledTier2(){return 0;}
static bool Negotiated0033(){return false;}
static bool Negotiated0042(){return false;}
static bool Negotiated0076(){return false;}
static bool n94=false,barriers=false,heaps=false,sm66=false;
static bool Negotiated0094(){return n94;}
static BOOL EnhancedBarriers(){return n94&&barriers;}
static bool DirectHeaps(){return n94&&heaps&&sm6;}
static bool ShaderModel66(){return DirectHeaps()&&sm66;}
struct D3D12DDI_PROTECTED_RESOURCE_SESSION_TYPE_COUNT_DATA_0074 {UINT NodeIndex;UINT Count;};
static bool r2=false;
static bool NegotiatedR2(){return r2;}
struct D3D12DDICAPS_UMD_BASED_COMMAND_QUEUE_PRIORITY_DATA_0023 {D3D12DDI_COMMAND_QUEUE_FLAGS SupportedQueueFlagsForGlobalRealtimeQueues;};
enum D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAGS_0030 {D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAG_0030_NONE=0};
struct D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_DATA_0030 {UINT NodeIndex;D3D12DDI_PROTECTED_RESOURCE_SESSION_SUPPORT_FLAGS_0030 Support;};
static constexpr int kTypedUavLoads = 1;
#ifndef ARRAYSIZE
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#endif
static void AdmissionUmdDiagnostic(const char *,HRESULT,const UINT *,UINT){}
/* ACTUAL_CAPS */
int main(){
 static_assert(sizeof(D3D12DDI_SWIZZLE_BIT_ENTRY)==1);
 static_assert(sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0003)==100);
 static_assert(sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0004)==104);
 static_assert(sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0001)==16);
 struct {unsigned pre;unsigned char data[256];unsigned post;} out;
 auto query=[&](D3D12DDICAPS_TYPE type,void *index,unsigned size){
  memset(&out,0xa5,sizeof(out));D3D12DDIARG_GETCAPS q={type,index,out.data,size};
  HRESULT hr=GetCaps({},&q);assert(out.pre==0xa5a5a5a5&&out.post==0xa5a5a5a5);
  for(unsigned n=size;n<256;n++)assert(out.data[n]==0xa5);return hr;
 };
 /* C21G: the expected registry, independently of agx_d3d12_volume_registry.h:
  * per element size (1-16 bytes) the AIL max tile (ail_get_max_tile_size),
  * then the square POT tiles largest first; layout i has slots i, i+1, ...
  * clamped at its element size's last shape */
 struct Shape {unsigned e,w,h,last;};
 std::vector<Shape> shapes;
 {const unsigned mw[5]={128,128,64,64,32},mh[5]={128,64,64,32,32};
  for(unsigned e=0;e<5;e++){
   const unsigned first=shapes.size();
   shapes.push_back({e,mw[e],mh[e],0});
   for(unsigned s=mw[e]==mh[e]?mw[e]/2:mw[e];s;s/=2)shapes.push_back({e,s,s,0});
   for(unsigned k=first;k<shapes.size();k++)shapes[k].last=shapes.size()-1;
  }}
 const UINT count=shapes.size();assert(count==38);
 auto slot=[&](UINT i,UINT k){return 0x100u+(i+k<shapes[i].last?i+k:shapes[i].last);};
 auto check_bits=[&](const D3D12DDI_SWIZZLE_BIT_ENTRY *bits,UINT i){
  const Shape &s=shapes[i];unsigned xb=0,yb=0;while((1u<<xb)<s.w)xb++;while((1u<<yb)<s.h)yb++;
  const unsigned n=s.e+xb+yb,bs=1u<<s.e;
  for(unsigned k=0;k<32;k++)assert(bits[k].Valid==(k<n));
  // the packed descriptor addresses every byte of its FULL block exactly once,
  // in AIL's order (byte + bs * (space_bits(x) | space_bits(y) << 1))
  std::vector<bool> seen(bs*s.w*s.h);
  for(unsigned y=0;y<s.h;y++)for(unsigned x=0;x<s.w;x++)for(unsigned byte=0;byte<bs;byte++){
   UINT source[4]={bs*x+byte,y,0,0},address=0,space=0;
   for(unsigned k=0;k<n;k++){auto v=bits[k];address|=((source[v.ChannelIndex]>>v.SourceBitIndex)&1u)<<k;}
   for(unsigned k=0;k<8;k++)space|=((x>>k)&1u)<<(2*k),space|=((y>>k)&1u)<<(2*k+1);
   assert(address==byte+bs*space&&address<seen.size()&&!seen[address]);seen[address]=true;
  }
 };
 /* the SM 6 shader caps: a 0012-sized answer ends before Int64Ops, a 0042-sized
  * one (0x2c bytes) carries it and leaves Native16BitOps zero */
 sm6=true;
 assert(query(D3D12DDICAPS_TYPE_SHADER,nullptr,sizeof(D3D12DDI_SHADER_CAPS_0012))==S_OK);
 assert(query(D3D12DDICAPS_TYPE_SHADER,nullptr,0x2c)==S_OK);
 {D3D12DDI_SHADER_CAPS_0015 c;memcpy(&c,out.data,sizeof(c));unsigned native16;memcpy(&native16,out.data+sizeof(c),4);
  assert(sizeof(c)==0x28&&c.Int64Ops==1&&c.WaveOps==1&&c.WaveLaneCountMax==32&&!c.DoubleOps&&!native16);}
 assert(reinterpret_cast<D3D12DDI_SHADER_CAPS_0012 *>(out.data)->ShaderSpecifiedStencilRef==1);
 sm6=false;
 for(unsigned size: {12u,16u}){
  assert(query(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,nullptr,size)==S_OK);
  auto *c=reinterpret_cast<D3D12DDI_TEXTURE_LAYOUT_CAPS_0001 *>(out.data);
  assert(c->DeviceDependentLayoutCount==count&&c->DeviceDependentSwizzleCount==count&&!c->Supports64KStandardSwizzle);
  if(size==16)assert(!c->SupportsRowMajorTexture);
 }
 for(UINT i=0;i<count;i++){
  assert(query(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,&i,8)==S_OK);
  UINT ids[2];memcpy(ids,out.data,8);assert(ids[0]==slot(i,0)&&ids[1]==slot(i,1));
  assert(query(D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,&i,100)==S_OK);
  D3D12DDI_SWIZZLE_PATTERN_DESC_0003 p;memcpy(&p,out.data,100);assert(!p.StackDepthSlices);
  for(unsigned n=0;n<32;n++)assert(!p.InterleavePatternXORSourceBits[n].Valid&&!p.InterleavePatternXOR2SourceBits[n].Valid);
  check_bits(p.InterleavePatternSourceBits,i);
  assert(query(D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,&i,104)==E_INVALIDARG);
  assert(query(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT1,&i,24)==E_NOTIMPL);
 }
 UINT bad=count;assert(query(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,&bad,8)==E_INVALIDARG);
 assert(query(D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,&bad,100)==E_INVALIDARG);
 assert(query(D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,nullptr,100)==E_INVALIDARG);
 assert(query(D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,nullptr,8)==E_INVALIDARG);
 D3D12DDIARG_GETCAPS q={D3D12DDICAPS_TYPE_TEXTURE_LAYOUT,nullptr,nullptr,16};assert(GetCaps({},&q)==E_NOTIMPL);
 assert(GetCaps({},nullptr)==E_NOTIMPL);
 // EXP1870: R1 runtimes keep E_NOTIMPL for the 0022 forms; R2+ runtimes get
 // the same registry (caps _0026, 3x6 patterns, the same interleave bits)
 assert(query(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,nullptr,20)==E_NOTIMPL);
 r2=true;
 static_assert(sizeof(D3D12DDI_TEXTURE_LAYOUT_CAPS_0026)==20);
 assert(query(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,nullptr,20)==S_OK);
 {auto *c=reinterpret_cast<D3D12DDI_TEXTURE_LAYOUT_CAPS_0026 *>(out.data);
  assert(c->DeviceDependentLayoutCount==count&&c->DeviceDependentSwizzleCount==count&&!c->Supports64KStandardSwizzle&&
         !c->SupportsRowMajorTexture&&!c->IndexableSwizzlePatterns);}
 assert(query(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,nullptr,16)==E_INVALIDARG);
 for(UINT i=0;i<count;i++){
  assert(query(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,&i,72)==S_OK);
  UINT ids[18];memcpy(ids,out.data,72);
  for(UINT k=0;k<18;k++)assert(ids[k]==slot(i,k%6));
  assert(query(D3D12DDICAPS_TYPE_SWIZZLE_PATTERN,&i,100)==S_OK);
  D3D12DDI_SWIZZLE_PATTERN_DESC_0003 legacy;memcpy(&legacy,out.data,100);
  assert(query(D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN,&i,sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0022))==S_OK);
  D3D12DDI_SWIZZLE_PATTERN_DESC_0022 p;memcpy(&p,out.data,sizeof(p));
  assert(!memcmp(p.InterleavePatternSourceBits,legacy.InterleavePatternSourceBits,32));
  for(unsigned n=0;n<32;n++)assert(!p.InterleavePatternXORSourceBits[n].Valid&&!p.InterleavePatternXOR2SourceBits[n].Valid&&
      !p.InterleavePatternXOR3SourceBits[n].Valid&&!p.InterleavePatternXOR4SourceBits[n].Valid&&
      !p.PostambleXORSourceBits[n].Valid&&!p.PostambleXOR2SourceBits[n].Valid);
  assert(!p.PostambleXORImmediate&&p.Flags==D3D12DDI_SWIZZLE_PATTERN_FLAGS_NONE);
 }
 assert(query(D3D12DDICAPS_TYPE_0022_TEXTURE_LAYOUT,&bad,72)==E_INVALIDARG);
 assert(query(D3D12DDICAPS_TYPE_0022_SWIZZLE_PATTERN,&bad,sizeof(D3D12DDI_SWIZZLE_PATTERN_DESC_0022))==E_INVALIDARG);
 r2=false;
 /* interface 0094: the options records of the pinned WDK. Only the 0089 form
  * carries EnhancedBarriersSupported, every shorter form ends before it */
 using Options=D3D12DDI_D3D12_OPTIONS_DATA_0089;
 static_assert(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003)==28);
 auto options=[&]{assert(query(D3D12DDICAPS_TYPE_D3D12_OPTIONS,nullptr,sizeof(Options))==S_OK);Options o;memcpy(&o,out.data,sizeof(o));return o;};
 barriers=heaps=sm6=true;
 assert(!options().EnhancedBarriersSupported&&options().ResourceBindingTier==D3D12DDI_RESOURCE_BINDING_TIER_2);
 for(auto type:{D3D12DDICAPS_TYPE_OPTIONS_0090,D3D12DDICAPS_TYPE_OPTIONS_0091,D3D12DDICAPS_TYPE_OPTIONS_0093})assert(query(type,nullptr,64)==E_NOTIMPL);
 n94=true;
 {const Options o=options();assert(o.EnhancedBarriersSupported==TRUE&&o.ResourceBindingTier==D3D12DDI_RESOURCE_BINDING_TIER_3);
  assert(!o.RaytracingTier&&!o.MeshShaderTier&&!o.VariableShadingRateTier&&!o.SamplerFeedbackTier&&!o.ViewInstancingTier);}
 for(unsigned size:{unsigned(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0003)),unsigned(sizeof(D3D12DDI_D3D12_OPTIONS_DATA_0033)),unsigned(offsetof(Options,EnhancedBarriersSupported))}){
  assert(query(D3D12DDICAPS_TYPE_D3D12_OPTIONS,nullptr,size)==S_OK);
  assert(reinterpret_cast<D3D12DDI_D3D12_OPTIONS_DATA_0003 *>(out.data)->ResourceBindingTier==D3D12DDI_RESOURCE_BINDING_TIER_3);}
 barriers=false;assert(!options().EnhancedBarriersSupported);
 heaps=false;assert(options().ResourceBindingTier==D3D12DDI_RESOURCE_BINDING_TIER_2);
 auto none=[&](D3D12DDICAPS_TYPE type,unsigned size){assert(query(type,nullptr,size)==S_OK);for(unsigned n=0;n<size;n++)assert(!out.data[n]);
  assert(query(type,nullptr,size-1)!=S_OK);};
 none(D3D12DDICAPS_TYPE_OPTIONS_0090,sizeof(D3D12DDI_OPTIONS_DATA_0090));
 none(D3D12DDICAPS_TYPE_OPTIONS_0091,sizeof(D3D12DDI_OPTIONS_DATA_0091));
 none(D3D12DDICAPS_TYPE_OPTIONS_0093,sizeof(D3D12DDI_OPTIONS_DATA_0093));
 /* the shader models: 6.5 is the last one unless 6.6 was asked for, and 6.6
  * takes the 64-bit integers with it (it would promise 64-bit atomics) */
 for(bool on:{false,true}){
  heaps=sm66=on;UINT n=0;D3D12DDI_SHADER_MODEL models[16]={};D3D12DDI_D3D12_SHADER_MODELS_DATA_0011 m={&n,nullptr};
  D3D12DDIARG_GETCAPS g={D3D12DDICAPS_TYPE_0011_SHADER_MODELS,nullptr,&m,sizeof(m)};
  assert(GetCaps({},&g)==S_OK&&n==(on?8u:7u));
  n=16;m.pShaderModelsSupported=models;assert(GetCaps({},&g)==S_OK&&n==(on?8u:7u));
  assert(models[n-1]==(on?D3D12DDI_SHADER_MODEL_6_6_RELEASE_0082:D3D12DDI_SHADER_MODEL_6_5_RELEASE_0071)&&!models[n]);
  assert(query(D3D12DDICAPS_TYPE_SHADER,nullptr,sizeof(D3D12DDI_SHADER_CAPS_0015))==S_OK);
  assert(reinterpret_cast<D3D12DDI_SHADER_CAPS_0015 *>(out.data)->Int64Ops==!on);
 }
 n94=heaps=sm66=sm6=false;
 puts("PASS exact WDK100/104 ABI immutable C21G registry/GetCaps buffer canaries/legacy mode");
}
