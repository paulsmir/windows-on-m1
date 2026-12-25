"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A zero instance or per-instance count produces no primitives and consumes
no index buffer/topology/state (D3D draw no-op contract). The generated
instanced DDIs validated those unused bindings first and set E_NOTIMPL.
Compile actual bodies; nonzero draws must still validate and submit. A draw
without a topology is legal and draws nothing: it is counted, because an error
from a draw DDI removes the device. Without an index buffer, or from past its
end, every index is 0: the draw is made (points, stream output, unordered
access) and the bindings are as before afterwards.
"""
import unittest
from test_d3d10_copy_bc_reinterpret import compile_run
from test_d3d11_generate_mips_formats import generated_body
from test_d3d11_legal_calls_keep_device import SCRIPT, cut

PREFIX=r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
using UINT=unsigned;using HRESULT=int;
#define E_NOTIMPL -1
#define FAILED(x) ((x)<0)
#define MESA_PRIM_COUNT 10
struct pipe_draw_info{unsigned index_size,mode;struct{void*resource;}index;unsigned instance_count,start_instance;bool primitive_restart;unsigned restart_index;};
struct pipe_draw_start_count_bias{unsigned start,count;int index_bias;};
struct pipe_resource{unsigned width0;};struct pipe_context{void*screen;void(*draw_vbo)(pipe_context*,pipe_draw_info*,unsigned,void*,pipe_draw_start_count_bias*,unsigned);};
struct Device{pipe_resource*index_buffer;unsigned index_size,primitive;pipe_context*pipe;void*windows;unsigned restart_index,ib_offset;};
static unsigned resolves,submits,receipts;static int error;
static Device*CastDevice(Device*d){return d;}
static void SetError(Device*,int e){error=e;}
static bool AgxWin32AsahiContextDrawReceipt(pipe_context*){++receipts;return false;}
static int AgxD3d10WindowsFlushRetire(void*){return 0;}
static unsigned skipped;static void AgxD3d10SkippedDraw(Device*,unsigned){++skipped;}
static void ResolveState(Device*){++resolves;}
static void util_draw_init_info(pipe_draw_info*i){*i={};}
static void AgxD3d10NoTargetReceipt(Device*,unsigned,unsigned){}
enum{PIPE_BIND_INDEX_BUFFER,PIPE_USAGE_DEFAULT};
static pipe_resource zero;static unsigned made,freed,zeroed;static bool full;
static pipe_resource*pipe_buffer_create(void*,int,int,unsigned bytes){if(full)return nullptr;zero.width0=bytes;++made;return &zero;}
static void pipe_buffer_write(pipe_context*,pipe_resource*r,unsigned,unsigned bytes,const uint8_t*p){assert(r==&zero);for(unsigned i=0;i<bytes;++i)assert(!p[i]);++zeroed;}
static void pipe_resource_reference(pipe_resource**p,pipe_resource*v){assert(*p==&zero&&!v);*p=v;++freed;}
static void*drawn;static unsigned drawnStart;
static void draw(pipe_context*,pipe_draw_info*i,unsigned,void*,pipe_draw_start_count_bias*d,unsigned){assert(i->instance_count==2 && d->count==3);
 assert(i->index.resource!=&zero||(i->index_size==2&&!d->start));drawn=i->index.resource;drawnStart=d->start;++submits;}
static void util_draw_arrays_instanced(pipe_context*,unsigned,unsigned,unsigned count,unsigned,unsigned instances){assert(count==3 && instances==2);++submits;}
'''

HELPERS=cut(SCRIPT,'struct AgxD3d10ZeroIndices {','/* EXP1064 receipt-only: a draw reaching')


class ZeroDraw(unittest.TestCase):
    def check(self,name,count):
        indexed=name=='DrawIndexedInstanced'
        args='UINT '+count+',UINT InstanceCount,UINT Start'+('Index' if indexed else 'Vertex')+'Location,'+('int BaseVertexLocation,' if indexed else '')+'UINT StartInstanceLocation'
        tail=',0,0,0' if indexed else ',0,0'
        compile_run(PREFIX+HELPERS+'static void '+name+'(Device*hDevice,'+args+'){\n'+generated_body(name)+'\n}\n#define call '+name+'\n'+r'''
int main(){pipe_context p={nullptr,draw};pipe_resource ib={64};Device d={nullptr,0,MESA_PRIM_COUNT,&p,nullptr,0,0};
'''+'call(&d,0,2'+tail+');call(&d,3,0'+tail+');'+r'''
 assert(!error && !resolves && !submits && !receipts);
'''+'call(&d,3,2'+tail+');'+r'''
 assert(!error && skipped==1 && !resolves && !submits && !receipts);
 d.primitive=3;d.index_buffer=&ib;d.index_size=4;error=0;
'''+'call(&d,3,2'+tail+');'+r'''
 assert(!error && skipped==1 && resolves==1 && submits==1 && receipts==1);
'''+('''
 assert(drawn==&ib);
 call(&d,3,2,16,0,0);assert(drawn==&zero && submits==2 && d.index_buffer==&ib && d.index_size==4);
 d.index_buffer=nullptr;d.index_size=0;call(&d,3,2,5,0,0);
 assert(drawn==&zero && submits==3 && !d.index_buffer && !d.index_size && made==2 && zeroed==2 && freed==2);
 /* one zero per index: AGX does not read 0 past the end */
 for(unsigned n : {1u,32u,33u,1001u}){AgxD3d10ZeroIndices z(&d,n);assert(z.buffer==&zero && zero.width0>=n*2 && !(zero.width0&3));}
 {AgxD3d10ZeroIndices z(&d,0xffffffffu);assert(!z.buffer && !d.index_buffer);}
 full=true;call(&d,3,2,5,0,0);assert(submits==3 && skipped==2 && !error);
''' if indexed else '')+'''
}
''')

    def test_indexed_instanced_zero_does_not_use_index_or_topology(self):
        self.check('DrawIndexedInstanced','IndexCountPerInstance')

    def test_instanced_zero_does_not_use_topology(self):
        self.check('DrawInstanced','VertexCountPerInstance')

if __name__=='__main__': unittest.main()
