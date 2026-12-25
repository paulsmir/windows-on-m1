"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP1976 RC43 probes bind an IB at +512. Recording rejected that legal view
before any stream ran; native indirect fetch must add the view base once,
independently of GPU StartIndexLocation and without changing another resource.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import ROOT, project
from test_d3d12_owner_allocation_failure import function

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'


def run(test, directory, source, cpp=False):
    p = directory / ('test.cpp' if cpp else 'test.c')
    p.write_text(source)
    result = subprocess.run(['clang++' if cpp else 'clang',
        '-std=c++11' if cpp else '-std=c11', '-fsanitize=address,undefined',
        str(p), '-o', str(directory / 'test')], capture_output=True, text=True)
    test.assertEqual(result.returncode, 0, result.stderr)
    result = subprocess.run([str(directory / 'test')], capture_output=True, text=True)
    test.assertEqual(result.returncode, 0, result.stderr)


class IndirectIndexOffset(unittest.TestCase):
    def test_owner_scopes_native_view_even_when_draw_fails(self):
        owner = function((WINSYS / 'agx_d3d12_windows.cpp').read_text(),
                         'extern "C" HRESULT AgxD3d12OwnerDraw(')
        site = owner[owner.index('  AgxD3d12DrawHeapBindings heap_bindings'):owner.index('  if (SUCCEEDED(hr)) hr = heap_bindings.Result;')]
        setter = function((WINSYS / 'agx_win32_asahi_scene.c').read_text(),
                          'void AgxWin32AsahiSetIndirectIndexBuffer(')
        code = r'''
#include <cassert>
#include <cstddef>
using LONGLONG=long long;using HRESULT=int;
#define S_OK 0
#define SUCCEEDED(x) ((x)>=0)
struct pipe_resource {};
struct pipe_draw_info {struct {pipe_resource *resource;} index;};
struct pipe_draw_start_count_bias {};
struct pipe_draw_indirect_info {unsigned draw_count;};
struct pipe_context {void (*draw_vbo)(pipe_context*,const pipe_draw_info*,unsigned,const pipe_draw_indirect_info*,const pipe_draw_start_count_bias*,unsigned);};
struct agx_context {pipe_context base;pipe_resource *windows_indirect_index_resource;unsigned windows_indirect_index_offset;};
static agx_context *agx_context(pipe_context *p){return reinterpret_cast<struct agx_context*>(p);}
struct AGX_D3D12_OWNER {pipe_context *Context;};
struct AgxD3d12DrawHeapBindings {AGX_D3D12_OWNER *owner;HRESULT Result;};
static int bind_draw_heaps(void*){return 1;}
static LONGLONG qpc_now(){return 0;}
static void AgxWin32AsahiSetDrawBindings(pipe_context*,int (*)(void*),void*){}
static int owner_expand_before_verdict(void){return 0;}
static void AgxWin32AsahiSetExpandBefore(pipe_context*,int){}
''' + setter + r'''
static unsigned calls,expected_offset;static pipe_resource ib;
static void draw_cb(pipe_context *p,const pipe_draw_info *info,unsigned,const pipe_draw_indirect_info *indirect,const pipe_draw_start_count_bias*,unsigned){
 auto *c=agx_context(p);++calls;
 assert(c->windows_indirect_index_resource==(indirect?info->index.resource:nullptr));
 assert(c->windows_indirect_index_offset==(indirect?expected_offset:0));
}
static void invoke(AGX_D3D12_OWNER *owner,bool indirect_call,bool fail){
 struct {unsigned IndexSize,IndexOffset;} value={4,512};auto *draw=&value;
 struct {bool Buffer;} args={indirect_call};auto *in=&args;
 pipe_context *pipe=owner->Context;pipe_draw_info info={{&ib}};
 pipe_draw_start_count_bias range={};pipe_draw_indirect_info indirect={2};HRESULT hr=fail?-1:0;
''' + site + r'''
 (void)bound;(void)drawn;auto *ctx=agx_context(pipe);
 assert(!ctx->windows_indirect_index_resource&&!ctx->windows_indirect_index_offset);
}
int main(){struct agx_context c={};c.base.draw_vbo=draw_cb;AGX_D3D12_OWNER o={&c.base};expected_offset=512;
 invoke(&o,true,false);invoke(&o,false,false);invoke(&o,true,true);assert(calls==2);
}
'''
        with tempfile.TemporaryDirectory() as td:
            run(self, Path(td), code, True)

    def test_owner_keeps_view_offset_out_of_gpu_start_index(self):
        text = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        draw = function(text, 'extern "C" HRESULT AgxD3d12OwnerDraw(')
        setup = draw[draw.index('  struct pipe_draw_info info ='):draw.index('  /* C39: stream-output targets')]
        code = r'''
#include <cassert>
using uint8_t=unsigned char;using uint16_t=unsigned short;
#define E_INVALIDARG (-1)
#define E_OUTOFMEMORY (-2)
#define MESA_SHADER_VERTEX 0
#define MESA_SHADER_FRAGMENT 1
#define unbind_stage(...) ((void)0)
#define release_samplers(...) ((void)0)
#define release_optional_stages(...) ((void)0)
#define AGX_D3D12_ZERO_INDICES_MAX (1u << 24)
struct pipe_resource {unsigned width0;};struct AGX_D3D12_OWNER {};
static pipe_resource zero={65536};static bool no_memory;static unsigned zero_count;
static pipe_resource *zero_indices(AGX_D3D12_OWNER *,unsigned count){zero_count=count;return no_memory?nullptr:&zero;}
struct AGX_D3D12_BUFFER {void *Resource;unsigned long long Bytes;};
struct AGX_D3D12_INDIRECT {AGX_D3D12_BUFFER *Buffer,*CountBuffer;unsigned MaxCount,Stride;unsigned long long Offset,CountOffset;};
struct Draw {unsigned StartInstance,InstanceCount,StartVertex,VertexCount,IndexSize,RestartIndex;int BaseVertex;unsigned long long IndexOffset;AGX_D3D12_BUFFER *IndexBuffer;AGX_D3D12_INDIRECT Indirect;};
struct pipe_draw_info {uint8_t mode;unsigned start_instance,instance_count;uint16_t index_size;struct {pipe_resource *resource;} index;bool primitive_restart;unsigned restart_index;};
struct pipe_draw_start_count_bias {unsigned start,count;int index_bias;};
struct pipe_draw_indirect_info {pipe_resource *buffer,*indirect_draw_count;unsigned offset,stride,draw_count,indirect_draw_count_offset;};
static int check(Draw *draw,bool zeros=false){unsigned mode=4;AGX_D3D12_OWNER *owner=nullptr;
''' + setup + r'''
 if(zeros){assert(info.index.resource==&zero&&info.index_size==2&&!range.start&&range.count==draw->VertexCount&&range.index_bias==-7&&!info.primitive_restart);return 1;}
 assert(info.index.resource==draw->IndexBuffer->Resource);
 assert(range.start==(in->Buffer ? 3u : 3u+unsigned(draw->IndexOffset/draw->IndexSize)));
 assert(range.index_bias==-7);
 if(in->Buffer)assert(indirect.buffer==in->Buffer->Resource&&indirect.draw_count==2);
 return 0;}
int main(){pipe_resource resource={4096};AGX_D3D12_BUFFER ib={&resource,4096},args=ib;
 Draw d={};d.StartVertex=3;d.BaseVertex=-7;d.IndexOffset=512;d.IndexBuffer=&ib;
 d.Indirect={&args,&args,2,20,2048,2112};
 for(unsigned bytes=2;bytes<=4;bytes+=2){d.IndexSize=bytes;assert(check(&d)==0);}
 d.Indirect.Buffer=nullptr;assert(check(&d)==0);
 d.Indirect.Buffer=&args;d.IndexOffset=4096;assert(check(&d)==E_INVALIDARG);
 d.IndexOffset=513;assert(check(&d)==E_INVALIDARG);
 /* no index buffer: a direct draw reads zeros, one per index; an indirect count is unknown */
 d={};d.BaseVertex=-7;d.IndexSize=2;d.VertexCount=40000;assert(check(&d,true)==1&&zero_count==40000);
 no_memory=true;assert(check(&d,true)==E_OUTOFMEMORY);no_memory=false;
 d.VertexCount=(1u<<24)+1;assert(check(&d,true)==E_INVALIDARG);d.VertexCount=3;
 d.Indirect={&args,nullptr,2,20,0,0};assert(check(&d,true)==E_INVALIDARG);
}
'''
        with tempfile.TemporaryDirectory() as td:
            run(self, Path(td), code, True)

    def test_zero_indices_cover_the_whole_draw(self):
        # AGX does not read 0 past the end of an index buffer: one zero per
        # index, written before use, kept until the owner goes.
        text = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        code = r'''
#include <cassert>
#include <initializer_list>
#include <cstdlib>
#include <cstring>
#include <cstdint>
enum {PIPE_BUFFER,PIPE_FORMAT_R8_UNORM,PIPE_USAGE_DEFAULT,PIPE_BIND_INDEX_BUFFER=4,PIPE_BIND_CONSTANT_BUFFER=8,PIPE_MAP_WRITE=2};
struct pipe_resource {unsigned width0,height0,depth0,array_size,target,format,usage,bind;unsigned char *memory;};
struct pipe_box {int x,width,height,depth;};struct pipe_transfer {};
static unsigned live,mapped,fail,bind=PIPE_BIND_INDEX_BUFFER;static pipe_transfer one;
struct pipe_screen {pipe_resource *resource_create(pipe_screen *,const pipe_resource *t){if(fail==1)return nullptr;
 assert(t->bind==bind&&t->target==PIPE_BUFFER);auto *r=new pipe_resource(*t);r->memory=(unsigned char*)malloc(t->width0);memset(r->memory,0xcc,t->width0);++live;return r;}};
struct pipe_context {void *buffer_map(pipe_context *,pipe_resource *r,int,int usage,const pipe_box *b,pipe_transfer **t){
  assert(usage==PIPE_MAP_WRITE&&!b->x&&unsigned(b->width)==r->width0);if(fail==2)return nullptr;++mapped;*t=&one;return r->memory;}
 void buffer_unmap(pipe_context *,pipe_transfer *){--mapped;}};
static void AgxWin32AsahiResourceRelease(pipe_resource **r){free((*r)->memory);delete *r;*r=nullptr;--live;}
struct AGX_D3D12_OWNER {pipe_screen *Screen;pipe_context *Context;pipe_resource *ZeroIndices,*ZeroConstants;};
''' + function(text, 'static struct pipe_resource *zero_buffer(') + function(text, 'static struct pipe_resource *zero_indices(') + function(text, 'static struct pipe_resource *zero_constants(') + r'''
int main(){pipe_screen screen;pipe_context context;AGX_D3D12_OWNER o={&screen,&context,nullptr,nullptr};
 pipe_resource *last=nullptr;
 for(unsigned count:{1u,32768u,32769u,100000u,3u,1u<<24}){auto *r=zero_indices(&o,count);
  assert(r&&r==o.ZeroIndices&&live==1&&!mapped&&r->width0>=count*2ull&&r->width0>=65536);
  for(unsigned i=0;i<r->width0;++i)assert(!r->memory[i]);
  if(count==32768||count==3)assert(r==last);last=r;}
 assert(o.ZeroIndices->width0==1u<<25);AgxWin32AsahiResourceRelease(&o.ZeroIndices);
 for(fail=1;fail<3;++fail)assert(!zero_indices(&o,1)&&!o.ZeroIndices&&!live&&!mapped);
 /* 64 KiB for unbound root constant buffers: only for a stage that has them, made once */
 bind=PIPE_BIND_CONSTANT_BUFFER;for(fail=1;fail<3;++fail)assert(!zero_constants(&o,1)&&!o.ZeroConstants&&!live);fail=0;
 assert(!zero_constants(&o,0)&&!live);auto *c=zero_constants(&o,4);
 assert(c&&c==o.ZeroConstants&&!o.ZeroIndices&&c->width0==65536&&live==1&&!mapped);
 for(unsigned i=0;i<65536;++i)assert(!c->memory[i]);
 fail=1;assert(zero_constants(&o,8)==c&&live==1);AgxWin32AsahiResourceRelease(&o.ZeroConstants);
}
'''
        with tempfile.TemporaryDirectory() as td:
            run(self, Path(td), code, True)
        self.assertIn('if (owner->ZeroIndices) AgxWin32AsahiResourceRelease(&owner->ZeroIndices);\n  if (owner->ZeroConstants) AgxWin32AsahiResourceRelease(&owner->ZeroConstants);',
                      text[text.index('  owner->Backend.Closing = 1;'):text.index('AgxWin32AsahiScreenDestroy(owner->Screen)')])
        replay = function((ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text(), 'static __declspec(noinline) HRESULT ReplayDraw(')
        self.assertIn('if (d.index_size && !d.index_heap) { /* zero indices: no strip cut */\n        draw.IndexSize = d.index_size;\n'
                      '        draw.BaseVertex = d.base_vertex;\n    } else if (d.index_size) {', replay)

    def test_recorder_admits_nonzero_index_view(self):
        text = (ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()
        record = function(text, 'static void RecordDraw(')
        refusal = record[record.index('    UINT refusal ='):record.index('    AgxD3d12Dispatch vs_bind = {}')]
        code = r'''
#include <cassert>
using UINT=unsigned;
const unsigned kListCommands=64,kDescriptorDsv=3;
struct Pso {unsigned vs_dwords=1,hs_dwords=0,ds_dwords=0,gs_dwords=0;struct {bool declared=false;} so;};
struct List {unsigned topology=4,rtvs=1,index_offset=512,commands=0;void *index_heap=(void*)1;struct {void *heap=(void*)1;} rtv[1];struct {unsigned kind=0;} dsv;};
static unsigned check(List *list,Pso *pso,bool indexed,bool indirect){
''' + refusal + r'''return refusal;}
int main(){List l;Pso p;
 for(unsigned bytes=2;bytes<=4;bytes+=2)for(unsigned count=0;count<=2;++count){
  (void)bytes;(void)count;assert(check(&l,&p,true,true)==0);
 }
 l.index_heap=nullptr;assert(check(&l,&p,true,true)==0); /* zero indices, no error */
 l.index_heap=(void*)1;l.commands=64;assert(check(&l,&p,true,true)==3);
}
'''
        with tempfile.TemporaryDirectory() as td:
            run(self, Path(td), code, True)

    def test_native_view_base_and_extent_follow_only_original_resource(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td); out = project(p / 'native')
            state = (out / 'src/gallium/drivers/asahi/agx_state.c').read_text()
            helper = function(state, 'static uint64_t\nagx_index_buffer_rsrc_ptr(')
            code = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#define ALIGN_POT(x,a) (((x)+(a)-1)&~((a)-1))
struct pipe_resource {unsigned width0;};
struct agx_resource {struct pipe_resource base;struct {size_t size_B,level_offsets_B[1];} layout;uint64_t gpu;};
struct agx_context {struct pipe_resource *windows_indirect_index_resource;unsigned windows_indirect_index_offset;bool any_faults;};
struct agx_batch {struct agx_context *ctx;};
struct pipe_draw_info {bool has_user_indices;unsigned index_size;union {struct pipe_resource *resource;} index;};
static struct agx_resource *last_read;
static struct agx_resource *agx_resource(struct pipe_resource *p){return (void*)p;}
static void agx_batch_reads(struct agx_batch *b,struct agx_resource *r){(void)b;last_read=r;}
static uint64_t agx_map_gpu(struct agx_resource *r){return r->gpu;}
static void AgxWin32AsahiMarkContextFault(struct agx_context *c,unsigned s){assert(s);c->any_faults=true;}
''' + helper + r'''
int main(void){
 struct agx_resource r={{4096},{4096,{0}},0x1100040000ull};
 struct agx_resource replacement={{128},{128,{0}},0x1100080000ull};
 struct agx_context c={&r.base,512,false};struct agx_batch b={&c};
 struct pipe_draw_info info={false,2,{&r.base}};size_t extent;
 for(unsigned bytes=2;bytes<=4;bytes+=2)for(unsigned count=0;count<=2;++count){
  info.index_size=bytes;
  uint64_t base=agx_index_buffer_rsrc_ptr(&b,&info,&extent);
  assert(!c.any_faults&&base==0x1100040200ull&&extent==3584&&last_read==&r);
  /* StartIndexLocation is relative to the rebased view, including record 2. */
  for(unsigned i=0;i<count;++i)assert(base+(3+i)*bytes==0x1100040200ull+(3+i)*bytes);
 }
 info.index.resource=&replacement.base;
 assert(agx_index_buffer_rsrc_ptr(&b,&info,&extent)==replacement.gpu&&extent==128);
 info.index.resource=&r.base;c.windows_indirect_index_resource=NULL;c.windows_indirect_index_offset=0;
 assert(agx_index_buffer_rsrc_ptr(&b,&info,&extent)==r.gpu&&extent==4096);
 c.windows_indirect_index_resource=&r.base;c.windows_indirect_index_offset=4096;
 assert(!agx_index_buffer_rsrc_ptr(&b,&info,&extent)&&c.any_faults);
 c.any_faults=false;c.windows_indirect_index_offset=3;
 assert(!agx_index_buffer_rsrc_ptr(&b,&info,&extent)&&c.any_faults);
}
'''
            run(self, p, code)
