"""OCCLUSION-DEFER: an occlusion ResolveQueryData no longer ends the open render pass.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Direct3D 9 on 12 resolves every occlusion query right after its End, inside the pass. The native resolve submits the
query's writer, so N queries in one pass cost N + 1 render jobs (Portal 2, EXP3398: 8.6 of 39 jobs of a slow frame).
The copies now wait in the owner and go into the compute batch together. What that must not change:
- the bytes at the destination, for counters and binary queries, never used queries and neighbouring bytes;
- a query begun again, a copy, a CPU read, a barrier, a destroyed destination or query heap, a full queue and the end
  of the execution all find the copies recorded before them;
- the replay defers only where it logged the barriers, and says so for every use a draw or dispatch makes.
The owner's own functions run against a model of Asahi's batches: a render's samples reach a query when the render is
submitted, compute work runs when the compute batch is, a begin on a busy query takes new storage.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT

OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'

PRELUDE = '#include "' + str(ROOT / 'tests/d3d12_wait_disabled_fixture.h') + '"\n' + r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>
using UINT=unsigned;using UINT64=uint64_t;using SIZE_T=size_t;using HRESULT=int;using LONG=int;using LONGLONG=long long;
using BOOL=int;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_OUTOFMEMORY (-2)
#define E_FAIL (-3)
#define DXGI_ERROR_DEVICE_HUNG (-4)
#define HEAP_ZERO_MEMORY 1
#define PIPE_QUERY_WAIT 1
#define PIPE_QUERY_TYPE_U64 3
#define PIPE_QUERY_PIPELINE_STATISTICS_SINGLE 10
#define PIPE_QUERY_TIMESTAMP 8
#define PIPE_QUERY_OCCLUSION_COUNTER 0
#define PIPE_QUERY_OCCLUSION_PREDICATE 1
#define PIPE_MAP_READ 1
#define AGX_D3D12_HEAP_STAGES 6
static void *GetProcessHeap(){return nullptr;}
static void *HeapAlloc(void *,unsigned,size_t n){return calloc(1,n);}
static void HeapFree(void *,unsigned,void *p){free(p);}
static unsigned GetEnvironmentVariableA(const char *n,char *out,unsigned size){const char *v=getenv(n);
 if(!v||strlen(v)>=size)return 0;strcpy(out,v);return (unsigned)strlen(v);}
struct pipe_resource {unsigned char data[8192];int refs;};
static int live_resources;
static pipe_resource *new_resource(){auto *r=new pipe_resource;memset(r->data,0xcc,sizeof(r->data));r->refs=1;++live_resources;return r;}
static void unref(pipe_resource *r){if(!--r->refs){delete r;--live_resources;}}
struct storage {uint64_t samples=0;bool written=false;int readers=0;};
struct pipe_query {unsigned type;std::shared_ptr<storage> s=std::make_shared<storage>();};
struct pipe_box {int x,y,z,width,height,depth;};
struct pipe_transfer {int unused;};
/* the model: one open render, one open compute batch */
static std::vector<std::function<void()>> render_work,compute_work;
static std::vector<pipe_query *> active;
static bool render_open;static unsigned renders,computes;
static bool faulted,fault_on_emit;
static void flush_render(){if(!render_open)return;++renders;render_open=false;for(auto &w:render_work)w();render_work.clear();}
static void flush_compute(){if(compute_work.empty())return;++computes;for(auto &w:compute_work)w();compute_work.clear();}
static void draw(unsigned samples){render_open=true;for(auto *q:active){auto s=q->s;s->written=true;
 render_work.push_back([s,samples]{s->samples+=samples;s->written=false;});}}
static void record(pipe_resource *dst,std::function<void()> w){++dst->refs;compute_work.push_back([dst,w]{w();unref(dst);});}
static void forget(pipe_query *q){for(size_t i=0;i<active.size();++i)if(active[i]==q){active.erase(active.begin()+i);return;}}
struct pipe_context {
 pipe_query *(*create_query)(pipe_context *,unsigned,unsigned)=[](pipe_context *,unsigned type,unsigned){return new pipe_query{type};};
 void (*destroy_query)(pipe_context *,pipe_query *)=[](pipe_context *,pipe_query *q){forget(q);delete q;};
 bool (*begin_query)(pipe_context *,pipe_query *)=[](pipe_context *,pipe_query *q){
  if(q->s->written||q->s->readers)q->s=std::make_shared<storage>(); /* agx_win32_query_reset */
  q->s->samples=0;active.push_back(q);return true;};
 bool (*end_query)(pipe_context *,pipe_query *)=[](pipe_context *,pipe_query *q){forget(q);return true;};
 void (*get_query_result_resource)(pipe_context *,pipe_query *,unsigned,unsigned,int,pipe_resource *,unsigned)=
  [](pipe_context *,pipe_query *q,unsigned,unsigned,int,pipe_resource *dst,unsigned at){
   if(q->s->written)flush_render();
   auto s=q->s;const bool binary=q->type==PIPE_QUERY_OCCLUSION_PREDICATE;++s->readers;
   record(dst,[=]{uint64_t v=binary?s->samples!=0:s->samples;memcpy(dst->data+at,&v,8);--s->readers;});
   if(fault_on_emit)faulted=true;};
 void (*clear_buffer)(pipe_context *,pipe_resource *,unsigned,unsigned,const void *,unsigned)=
  [](pipe_context *,pipe_resource *dst,unsigned at,unsigned bytes,const void *,unsigned){
   record(dst,[=]{memset(dst->data+at,0,bytes);});};
 void (*resource_copy_region)(pipe_context *,pipe_resource *,unsigned,unsigned,unsigned,unsigned,pipe_resource *,unsigned,const pipe_box *)=
  [](pipe_context *,pipe_resource *dst,unsigned,unsigned x,unsigned,unsigned,pipe_resource *src,unsigned,const pipe_box *b){
   const int from=b->x,bytes=b->width;++src->refs;record(dst,[=]{memmove(dst->data+x,src->data+from,bytes);unref(src);});};
 void *(*buffer_map)(pipe_context *,pipe_resource *,unsigned,unsigned,const pipe_box *,pipe_transfer **)=
  [](pipe_context *,pipe_resource *r,unsigned,unsigned,const pipe_box *b,pipe_transfer **t){static pipe_transfer one;
   flush_render();flush_compute();*t=&one;return (void *)(r->data+b->x);};
 void (*buffer_unmap)(pipe_context *,pipe_transfer *)=[](pipe_context *,pipe_transfer *){};
};
struct AGX_D3D12_BUFFER {void *Resource;uint64_t Bytes;};
struct AGX_D3D12_OWNER {pipe_context *Context;UINT PendingDispatches,PendingCopies;
@@FIELDS@@
};
struct OwnerLock {OwnerLock(AGX_D3D12_OWNER *){}};
static int foreign,local_work;
static void owner_job_foreign(){++foreign;}
static void owner_job_local(){++local_work;}
static const void *owner_job_resolve_take(){return nullptr;}
static void owner_job_place(const void *,unsigned long long,unsigned long long){}
static BOOL AdmissionUmdMeasureEnabled(){return FALSE;}
static void AdmissionUmdDiagnostic(const char *,HRESULT,const UINT *,UINT){}
static void receipt(const char *,HRESULT,UINT,UINT,UINT,UINT=0,UINT=0){}
static void AgxWin32AsahiContextResolving(pipe_context *,int){}
static void AgxWin32AsahiContextNamed(pipe_context *,int){}
static int AgxWin32AsahiContextFaulted(pipe_context *){return faulted;}
static void AgxWin32AsahiResourceRelease(pipe_resource **r){unref(*r);*r=nullptr;}
static HRESULT owner_failure(AGX_D3D12_OWNER *,HRESULT hr){return hr;}
static void AgxD3d12OwnerRecordError(AGX_D3D12_OWNER *,HRESULT){}
static bool owner_stats_no_ps(){return false;}
static void owner_stats_no_ps_receipt(unsigned){}
'''

# a base without the change: nothing is ever deferred
BASE = r'''
extern "C" void AgxD3d12OwnerOcclusionDefer(AGX_D3D12_OWNER *,unsigned){}
extern "C" void AgxD3d12OwnerOcclusionOrder(AGX_D3D12_OWNER *,const AGX_D3D12_BUFFER *,unsigned long long,unsigned long long,int){}
'''

HARNESS = r'''
static pipe_context pipe_;static AGX_D3D12_OWNER owner_storage;static AGX_D3D12_OWNER *const owner=&owner_storage;
static AGX_D3D12_QUERY_HEAP *heap;static AGX_D3D12_BUFFER dst;
static uint64_t at(const AGX_D3D12_BUFFER &b,unsigned i){uint64_t v;memcpy(&v,static_cast<pipe_resource *>(b.Resource)->data+8*i,8);return v;}
static const uint64_t untouched=0xccccccccccccccccull;
static AGX_D3D12_BUFFER buffer(){return {new_resource(),8192};}
static void execute_begin(){AgxD3d12OwnerResolveExecution(owner,1,1);renders=computes=0;}
static void execute_end(){AgxD3d12OwnerResolveExecution(owner,0,0);flush_render();flush_compute();}
static void begin(unsigned i,unsigned type=0){assert(AgxD3d12OwnerQuery(owner,heap,type,i,1)==S_OK);}
static void end(unsigned i,unsigned type=0){assert(AgxD3d12OwnerQuery(owner,heap,type,i,0)==S_OK);}
static HRESULT try_resolve(unsigned i,unsigned n,AGX_D3D12_BUFFER &to,uint64_t offset,unsigned type=0){
 AgxD3d12OwnerOcclusionDefer(owner,1);return AgxD3d12OwnerResolveQueries(owner,heap,type,i,n,&to,offset);}
static void resolve(unsigned i,unsigned n,AGX_D3D12_BUFFER &to,uint64_t offset,unsigned type=0){assert(try_resolve(i,n,to,offset,type)==S_OK);}
static void query(unsigned i,unsigned samples,unsigned type=0){begin(i,type);draw(samples);end(i,type);}
static void setup(unsigned queries=2000){owner->Context=&pipe_;assert(AgxD3d12OwnerCreateQueryHeap(owner,0,queries,&heap)==S_OK);dst=buffer();}
static void done(){AgxD3d12OwnerDestroyQueryHeap(owner,heap);AgxD3d12OwnerDestroyBuffer(owner,&dst);assert(!live_resources);}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"line %d: %s (renders %u computes %u)\n",__LINE__,#x,renders,computes);exit(1);}}while(0)
'''


def between(text, begin, end):
    at = text.index(begin)
    return text[at:text.index(end, at)]


def function(text, signature):
    return between(text, signature, '\n}\n') + '\n}\n'


class OcclusionDefer(unittest.TestCase):
    def run_owner(self, main, env=None):
        text = OWNER.read_text()
        fields = between(text, '  struct {\n    struct pipe_query *Query;', '  LONGLONG DispatchTicks[4];')
        head = between(text, '#define AGX_D3D12_OWNER_OV3 1', '/* The D3D10 frontend')
        defines = '\n'.join(line for line in text.splitlines() if line.startswith('#define AGX_D3D12_OCCLUSION_'))
        copy = (function(text, 'static HRESULT owner_copy_buffer(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *dst, unsigned long long dst_offset,\n'
                               '                                 const AGX_D3D12_BUFFER *src, unsigned long long src_offset, unsigned long long bytes,\n'
                               '                                 int named) {') +
                function(text, 'extern "C" HRESULT AgxD3d12OwnerCopy('))
        read = function(text, 'extern "C" HRESULT AgxD3d12OwnerReadBuffer(AGX_D3D12_OWNER *owner, const AGX_D3D12_BUFFER *buffer,')
        destroy = function(text, 'extern "C" void AgxD3d12OwnerDestroyBuffer(AGX_D3D12_OWNER *owner, AGX_D3D12_BUFFER *buffer) {')
        queries = between(text, 'struct AGX_D3D12_QUERY_HEAP {', '/* C7c:')
        base = '' if 'AgxD3d12OwnerOcclusionDefer' in text else BASE
        slots = '#define AGX_D3D12_OCCLUSION_TARGET_SLOTS 8u'
        if not base:
            self.assertIn(slots + '\n', (OWNER.parent / 'agx_d3d12_windows.h').read_text())
        source = (slots + '\n' + defines + '\n' + PRELUDE.replace('@@FIELDS@@', fields) + 'struct AGX_D3D12_QUERY_HEAP;\n' + head + destroy +
                  read + copy + base + queries + HARNESS + main)
        with tempfile.TemporaryDirectory(prefix='occlusion-defer-') as td:
            p = Path(td)
            (p / 'test.cpp').write_text(source)
            build = subprocess.run(['clang++', '-std=c++17', '-g', '-fsanitize=address,undefined', str(p / 'test.cpp'),
                                    '-o', str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(p / 'test')], capture_output=True, text=True, timeout=60,
                                 env={**os.environ, **(env or {})})
            self.assertEqual(run.returncode, 0, run.stderr)

    def test_queries_of_one_pass_give_one_render_job(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 draw(1);for(unsigned i=0;i<21;++i){query(i,100+i);resolve(i,1,dst,8*i);draw(3);}
 CHECK(renders==0);execute_end();CHECK(renders==1&&computes==1);
 for(unsigned i=0;i<21;++i)CHECK(at(dst,i)==100+i);CHECK(at(dst,21)==untouched);
 done();return 0;}''')

    def test_the_way_back_is_the_native_resolve(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 for(unsigned i=0;i<5;++i){query(i,7+i);resolve(i,1,dst,8*i);draw(3);}
 execute_end();CHECK(renders==6);for(unsigned i=0;i<5;++i)CHECK(at(dst,i)==7+i);
 done();return 0;}''', {'APPLE_AGX_D3D12_OCCLUSION_DEFER': '0'})

    def test_a_resolve_the_replay_did_not_allow_is_native(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 query(0,5);assert(AgxD3d12OwnerResolveQueries(owner,heap,0,0,1,&dst,0)==S_OK);CHECK(renders==1);
 query(1,6);resolve(1,1,dst,8);CHECK(renders==1); /* one permission, one resolve */
 query(2,7);assert(AgxD3d12OwnerResolveQueries(owner,heap,0,2,1,&dst,16)==S_OK);CHECK(renders==2);
 execute_end();CHECK(at(dst,0)==5&&at(dst,1)==6&&at(dst,2)==7);done();return 0;}''')

    def test_values_binary_ranges_unused_and_neighbours(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 begin(0);begin(1,1);draw(40);end(1,1);draw(2);end(0); /* a counter and a binary query overlap in one pass */
 query(2,0,1);query(3,9);                               /* nothing visible; slot 4 is never used */
 resolve(0,1,dst,8);resolve(1,2,dst,16,1);resolve(3,2,dst,40);
 query(4,77);                                           /* used only after its resolve: that stays zero */
 execute_end();CHECK(renders==1);
 CHECK(at(dst,0)==untouched&&at(dst,1)==42&&at(dst,2)==1&&at(dst,3)==0&&at(dst,4)==untouched&&at(dst,5)==9&&at(dst,6)==0&&at(dst,7)==untouched);
 done();return 0;}''')

    def test_two_resolves_to_one_place_keep_their_order(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 query(0,5);resolve(0,1,dst,0);query(1,6);resolve(1,1,dst,0);resolve(9,1,dst,8);query(2,4);resolve(2,1,dst,8);
 resolve(0,1,dst,16);resolve(9,1,dst,16);
 execute_end();CHECK(renders==1&&at(dst,0)==6&&at(dst,1)==4&&at(dst,2)==0);done();return 0;}''')

    def test_a_query_begun_again_keeps_the_resolved_value(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 query(0,5);resolve(0,1,dst,0);query(1,8);resolve(1,1,dst,8);
 query(0,50);resolve(0,1,dst,16);CHECK(renders==1); /* the second begin found the first value copied */
 execute_end();CHECK(renders==2&&at(dst,0)==5&&at(dst,1)==8&&at(dst,2)==50);done();return 0;}''')

    def test_copies_see_the_result_and_others_pass_by(self):
        self.run_owner(r'''
int main(){setup();AGX_D3D12_BUFFER other=buffer();execute_begin();
 query(0,5);resolve(0,1,dst,64);
 assert(AgxD3d12OwnerCopy(owner,&other,0,&dst,0,64)==S_OK);  /* the same buffer beside the result */
 assert(AgxD3d12OwnerCopy(owner,&dst,72,&other,512,8)==S_OK);
 draw(1);CHECK(renders==0);
 assert(AgxD3d12OwnerCopy(owner,&other,128,&dst,64,8)==S_OK);CHECK(renders==1); /* reads it */
 query(1,6);resolve(1,1,dst,80);memset(static_cast<pipe_resource *>(other.Resource)->data+256,0x11,8);
 assert(AgxD3d12OwnerCopy(owner,&dst,80,&other,256,8)==S_OK); /* overwrites it */
 execute_end();CHECK(at(other,16)==5&&at(dst,8)==5&&at(dst,10)==0x1111111111111111ull);
 AgxD3d12OwnerDestroyBuffer(owner,&other);done();return 0;}''')

    def test_predication_and_counted_indirect_read_on_the_cpu(self):
        self.run_owner(r'''
int main(){setup();execute_begin();uint64_t v=1;
 query(0,0,1);resolve(0,1,dst,8,1);query(1,3,1);resolve(1,1,dst,16,1);
 assert(AgxD3d12OwnerReadBuffer(owner,&dst,8,8,&v)==S_OK);CHECK(v==0);
 assert(AgxD3d12OwnerReadBuffer(owner,&dst,16,8,&v)==S_OK);CHECK(v==1);
 execute_end();done();return 0;}''')

    def test_barriers_and_uses(self):
        self.run_owner(r'''
int main(){setup();AGX_D3D12_BUFFER other=buffer();execute_begin();
 query(0,5);resolve(0,1,dst,64);draw(1);
 AgxD3d12OwnerOcclusionOrder(owner,&other,0,~0ull,1);AgxD3d12OwnerOcclusionOrder(owner,&dst,0,64,1);
 AgxD3d12OwnerOcclusionOrder(owner,&dst,72,~0ull,0);CHECK(renders==0&&compute_work.empty());
 AgxD3d12OwnerOcclusionOrder(owner,&dst,0,65,1);CHECK(renders==1&&compute_work.size()==1);
 query(1,6);resolve(1,1,dst,72);AgxD3d12OwnerOcclusionOrder(owner,&dst,79,80,0);CHECK(renders==2);
 query(2,7);resolve(2,1,other,0);AgxD3d12OwnerOcclusionOrder(owner,nullptr,0,0,1);CHECK(renders==3); /* names nothing */
 execute_end();CHECK(at(dst,8)==5&&at(dst,9)==6&&at(other,0)==7);
 AgxD3d12OwnerDestroyBuffer(owner,&other);done();return 0;}''')

    def test_a_full_queue_and_a_resolve_larger_than_it(self):
        self.run_owner(r'''
int main(){setup();execute_begin();
 for(unsigned i=0;i<1000;++i){query(i,1+i);resolve(i,1,dst,8*i);}
 CHECK(renders>0&&renders<10); /* full: copied, then deferred on */
 execute_end();CHECK(renders<10);for(unsigned i=0;i<1000;++i)CHECK(at(dst,i)==1+i);
 AGX_D3D12_BUFFER other=buffer();execute_begin();
 for(unsigned i=0;i<900;++i)query(i,2+i);resolve(0,3,other,0);resolve(0,900,other,0);execute_end();
 for(unsigned i=0;i<900;++i)CHECK(at(other,i)==2+i);
 /* more destinations than the owner tells apart */
 AGX_D3D12_BUFFER many[40];execute_begin();
 for(unsigned i=0;i<40;++i){many[i]=buffer();query(i,3+i);resolve(i,1,many[i],8);}
 execute_end();for(unsigned i=0;i<40;++i){CHECK(at(many[i],1)==3+i);AgxD3d12OwnerDestroyBuffer(owner,&many[i]);}
 AgxD3d12OwnerDestroyBuffer(owner,&other);done();return 0;}''')

    def test_destroyed_destination_and_query_heap(self):
        self.run_owner(r'''
int main(){setup();AGX_D3D12_BUFFER gone=buffer(),keep=buffer();execute_begin();
 query(0,5);resolve(0,1,gone,0);AgxD3d12OwnerDestroyBuffer(owner,&gone);
 query(1,6);resolve(1,1,keep,0);
 AgxD3d12OwnerDestroyQueryHeap(owner,heap);assert(AgxD3d12OwnerCreateQueryHeap(owner,0,4,&heap)==S_OK);
 execute_end();CHECK(at(keep,0)==6);AgxD3d12OwnerDestroyBuffer(owner,&keep);done();return 0;}''')

    def test_lists_and_queues_leave_nothing_behind(self):
        self.run_owner(r'''
int main(){setup();
 for(unsigned round=0;round<3;++round){ /* one execution of two lists, then the next queue's */
  execute_begin();query(0,5+round);resolve(0,1,dst,0);query(1,6+round);resolve(1,1,dst,8);
  AgxD3d12OwnerResolveExecution(owner,0,0);CHECK(compute_work.size()==2&&renders==1); /* before the submission */
  flush_compute();CHECK(at(dst,0)==5+round&&at(dst,1)==6+round); /* what the CPU reads after the fence */
 }
 done();return 0;}''')

    def test_statistics_resolves_keep_their_order(self):
        self.run_owner(r'''
int main(){setup();AGX_D3D12_QUERY_HEAP *stamps;assert(AgxD3d12OwnerCreateQueryHeap(owner,1,1,&stamps)==S_OK);
 execute_begin();query(0,5);resolve(0,1,dst,0);
 assert(AgxD3d12OwnerResolveQueries(owner,stamps,2,0,1,&dst,8)==S_OK);CHECK(renders==0); /* beside it */
 assert(AgxD3d12OwnerResolveQueries(owner,stamps,2,0,1,&dst,0)==S_OK);
 execute_end();CHECK(at(dst,0)==0&&at(dst,1)==0);AgxD3d12OwnerDestroyQueryHeap(owner,stamps);done();return 0;}''')

    def test_a_fault_is_reported_and_drops_the_queue(self):
        self.run_owner(r'''
int main(){setup();execute_begin();query(0,5);resolve(0,1,dst,0);query(1,5);resolve(1,1,dst,8);
 fault_on_emit=true;execute_end();CHECK(faulted&&renders==1);
 CHECK(try_resolve(0,1,dst,0)==DXGI_ERROR_DEVICE_HUNG);execute_end();done();return 0;}''')


USES = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
using UINT=unsigned;using UINT64=uint64_t;
#define AGX_D3D12_OCCLUSION_TARGET_SLOTS 8u
enum:UINT{kUavSlots=3,kSrvSlots=4,kCbSlots=2};
struct AGX_D3D12_OWNER{};struct AGX_D3D12_BUFFER{void *Resource;};
struct AgxD3d12Heap{void *native;UINT64 bytes;};
struct AgxD3d12Descriptor{AgxD3d12Heap *heap;UINT64 offset,bytes;AgxD3d12Heap *counter;UINT counter_offset;};
struct AgxD3d12Indirect{AgxD3d12Heap *args;UINT64 args_offset;UINT stride,max_count,record_bytes;AgxD3d12Heap *count;UINT64 count_offset;};
struct AgxD3d12VertexBuffer{AgxD3d12Heap *heap;UINT64 offset;UINT stride,size;};
struct AgxD3d12SoTarget{AgxD3d12Heap *heap,*filled;UINT64 offset,size,filled_offset;};
struct AgxD3d12Dispatch{AgxD3d12Heap *uav_heap[kUavSlots];UINT64 uav_offset[kUavSlots];const AgxD3d12Descriptor *uav_descriptor[kUavSlots];
 AgxD3d12Heap *srv_heap[kSrvSlots];UINT64 srv_offset[kSrvSlots];const AgxD3d12Descriptor *srv_descriptor[kSrvSlots];
 AgxD3d12Heap *cb_heap[kCbSlots];UINT64 cb_offset[kCbSlots];const AgxD3d12Descriptor *cb_descriptor[kCbSlots];AgxD3d12Indirect indirect;};
struct AgxD3d12Draw{AgxD3d12Dispatch vs_bind,ps_bind;AgxD3d12VertexBuffer vb[2];AgxD3d12Heap *index_heap;UINT64 index_offset;UINT index_size,index_bytes;AgxD3d12Indirect indirect;AgxD3d12SoTarget so[2];};
struct AgxD3d12OptionalBinds{const AgxD3d12Dispatch *gs,*hs,*ds;};
struct AgxD3d12JobBarrierRecord{UINT position,type,flags,before,after,id;const AgxD3d12Heap *heap;UINT64 lo,hi;};
static UINT64 HeapSpanEnd(const AgxD3d12Heap *h,UINT64){return h->bytes;}
static AGX_D3D12_BUFFER HeapBuffer(const AgxD3d12Heap *h){return {h->native};}
static AgxD3d12Heap *UavCounter(const AgxD3d12Descriptor &d,UINT *offset){*offset=d.counter_offset;return d.counter;}
static int a,b;static AgxD3d12Heap result={&a,4096},other={&b,4096},bare={nullptr,4096};
static unsigned waiting=1;static std::string log_;
static unsigned AgxD3d12OwnerOcclusionTargets(AGX_D3D12_OWNER *,const void **r){if(waiting)r[0]=&a;return waiting;}
static void AgxD3d12OwnerOcclusionOrder(AGX_D3D12_OWNER *,const AGX_D3D12_BUFFER *u,uint64_t lo,uint64_t hi,int barrier){
 char t[80];snprintf(t,sizeof(t),"%s%s%llu-%llu ",barrier?"!":"",u?u->Resource==&a?"":"other ":"all ",(unsigned long long)lo,(unsigned long long)hi);log_+=t;}
static void AgxD3d12OwnerResolveBarrier(AGX_D3D12_OWNER *,const AGX_D3D12_BUFFER *){}
static AGX_D3D12_OWNER owner;
'''
USES_MAIN = r'''
static void want(int line,const char *text){if(log_!=text){fprintf(stderr,"line %d: got \"%s\" want \"%s\"\n",line,log_.c_str(),text);exit(1);}log_.clear();}
#define WANT(t) want(__LINE__,t)
#define DRAW(set,t) {AgxD3d12Draw d={};AgxD3d12OptionalBinds o={};AgxD3d12Dispatch s={};(void)s;set;OcclusionDraw(&owner,d,o);WANT(t);}
#define BARRIER(type,flags,heap,t) {AgxD3d12JobBarrierRecord r={0,type,flags,0,0,0,heap,64,128};ReplayResolveBarrier(&owner,r);WANT(t);}
int main(){
 const AgxD3d12Descriptor view={&result,16,8,nullptr,0},counted={&other,0,8,&result,32};
 DRAW(d.vb[0].heap=&other;d.index_heap=&result,""); /* not indexed */
 DRAW(d.vb[1]=(AgxD3d12VertexBuffer{&result,8,4,24}),"8-32 ");
 DRAW(d.index_heap=&result;d.index_offset=4;d.index_size=2;d.index_bytes=6,"4-10 ");
 DRAW(d.indirect=(AgxD3d12Indirect{&result,8,32,3,20,&result,256}),"8-92 256-260 ");
 DRAW(d.so[1]=(AgxD3d12SoTarget{&other,&result,0,64,128}),"128-132 ");
 DRAW(d.so[0]=(AgxD3d12SoTarget{&result,&other,8,64,0}),"8-72 ");
 DRAW(d.vs_bind.srv_descriptor[3]=&view;d.ps_bind.cb_heap[1]=&result;d.ps_bind.cb_offset[1]=256,"16-24 256-4096 ");
 DRAW(d.ps_bind.uav_descriptor[2]=&counted;d.vs_bind.uav_heap[0]=&result,"0-4096 32-36 ");
 DRAW(s.cb_descriptor[0]=&view;o.gs=&s;o.ds=&s,"16-24 16-24 ");
 DRAW(s.srv_heap[0]=&result;o.hs=&s,"0-4096 ");
 AgxD3d12Dispatch c={};c.srv_heap[1]=&other;c.uav_descriptor[0]=&view;c.indirect={&result,0,12,1,12,nullptr,0};
 OcclusionDispatch(&owner,c);WANT("16-24 0-12 ");
 waiting=0;OcclusionDispatch(&owner,c);WANT("");DRAW(d.vb[0].heap=&result,"");
 BARRIER(0,0,&result,"!64-128 ");BARRIER(2,0,&result,"!64-128 ");BARRIER(3,0,&result,"!64-128 ");
 BARRIER(1,0,&other,"!all 0-0 ");BARRIER(3,8,&other,"!all 0-0 ");BARRIER(0,0,nullptr,"!all 0-0 ");BARRIER(2,0,nullptr,"!all 0-0 ");
 BARRIER(0,0,&other,"!other 64-128 ");BARRIER(0,0,&bare,"");
 return 0;}
'''


class ReplayUses(unittest.TestCase):
    """WHAT REAL BUG: a binding or barrier kind left out reads a result before its copy."""

    def test_every_binding_and_barrier_kind(self):
        text = DDI.read_text()
        code = (between(text, 'struct OcclusionUses {', '/* R5 overlap: may another heap map') +
                function(text, 'static void ReplayResolveBarrier('))
        with tempfile.TemporaryDirectory(prefix='occlusion-uses-') as td:
            p = Path(td)
            (p / 'test.cpp').write_text(USES + code + USES_MAIN)
            build = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                                    str(p / 'test.cpp'), '-o', str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(p / 'test')], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stderr)


class Wiring(unittest.TestCase):
    """The replay's side: which commands reach the owner's order calls."""

    def test_owner_entries_that_touch_a_buffer(self):
        text = OWNER.read_text()
        for name, work in (('AgxD3d12OwnerClearUav', 'pipe->clear_buffer('), ('AgxD3d12OwnerCopyTexture', 'staged_download('),
                           ('AgxD3d12OwnerSetHeap', 'owner->PendingHeaps[stage] = *binding;')):
            with self.subTest(name):
                fn = text[text.index('extern "C" HRESULT ' + name + '('):]
                fn = fn[:fn.index('\n}\n')]
                self.assertLess(fn.index('owner_occlusion_order('), fn.index(work))
        for name in ('AgxD3d12OwnerPreparePresent(', 'submit_owner(', 'AgxD3d12OwnerDestroy(', 'AgxD3d12OwnerAfterEarlierWork('):
            with self.subTest(name):
                fn = text[text.rindex(name + 'AGX_D3D12_OWNER *owner'):]
                fn = fn[:fn.index('\n}\n')]
                self.assertIn('owner_occlusion_drain(', fn)

    def test_replay_order(self):
        text = DDI.read_text()
        replay = text[text.index('static HRESULT ReplayAndSubmit('):]
        replay = replay[:replay.index('\n}\n')]
        # a list whose barriers were not logged finds nothing deferred by an earlier list
        lost = replay.index('if (list->job_barriers_lost) AgxD3d12OwnerOcclusionOrder(')
        self.assertLess(lost, replay.index('for (UINT c = 0; SUCCEEDED(hr) && c < list->commands; ++c)'))
        allow = replay.index('AgxD3d12OwnerOcclusionDefer(owner, !list->resolve_barriers_lost && !JobHeapAlias(q.dst))')
        self.assertLess(allow, replay.index('hr = AgxD3d12OwnerResolveQueries('))
        draw = text[text.index('HRESULT ReplayDraw(AGX_D3D12_OWNER *owner, const AgxD3d12Draw &d'):]
        draw = draw[:draw.index('\n}\n')]
        self.assertLess(draw.index('OcclusionDraw('), draw.index('SetStageHeap('))
        dispatch = text[text.index('HRESULT ReplayDispatch(AGX_D3D12_OWNER *owner, const AgxD3d12Dispatch &dispatch) {'):]
        dispatch = dispatch[:dispatch.index('\n}\n')]
        self.assertLess(dispatch.index('OcclusionDispatch('), dispatch.index('SetStageHeap('))


if __name__ == '__main__':
    unittest.main()
