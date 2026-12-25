"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A D3D buffer RTV has FirstElement/NumElements (WDK d3d10umddi.h), not
texture array slices. Creation refused all such views, including legal
INDEX|RT buffers; clears must address only the typed element range.
Compile the actual projected creation function, with reference ownership
and bounds checks observable at its native boundary.
"""
import ast
import os
from pathlib import Path
import unittest
from test_d3d10_copy_bc_reinterpret import SCRIPT, ROOT, compile_run


def projected(name):
    rel = 'src/gallium/frontends/d3d10umd/' + name
    text = (Path(os.environ.get('AGX_LOCAL_TREE', ROOT / '.local')) / 'reference/mesa' / rel).read_text()
    for node in ast.walk(ast.parse(SCRIPT.read_text())):
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id == 'change':
            if isinstance(node.args[0], ast.Constant) and node.args[0].value == rel:
                for old, new in ast.literal_eval(node.args[2]):
                    assert old in text, old[:80]
                    text = text.replace(old, new)
    return text


def body(text, name):
    start = text.index('\n' + name + '(')
    start = text.index('{', start)
    end = text.index('\n}', start)
    return text[start:end+2]


PREFIX = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
using UINT=unsigned;using UINT64=uint64_t;
#define LOG_ENTRYPOINT()
#define LOG_UNSUPPORTED(x)
#define ASSERT(x) assert(x)
#define FALSE 0
#define E_NOTIMPL -1
#define PIPE_BUFFER 0
#define PIPE_TEXTURE_2D 2
#define PIPE_TEXTURE_3D 3
#define PIPE_FORMAT_NONE NONE
#define S_OK 0
#define D3D10_DDI_BIND_RENDER_TARGET 1
#define D3D10_DDI_BIND_PRESENT 2
#define PIPE_BIND_RENDER_TARGET 1
#define DXGI_FORMAT_UNKNOWN 0
#define D3D10DDIRESOURCE_BUFFER 1
#define D3D10DDIRESOURCE_TEXTURE1D 2
#define D3D10DDIRESOURCE_TEXTURE2D 3
#define D3D10DDIRESOURCE_TEXTURE3D 4
#define D3D10DDIRESOURCE_TEXTURECUBE 5
enum pipe_format { NONE,RGBA8,R32F,SRGB8,FP16 };
struct pipe_resource {unsigned target,width0;int refs;};
struct pipe_surface {pipe_resource*texture;pipe_format format;unsigned level,first_layer,last_layer;};
struct pipe_screen {bool(*is_format_supported)(pipe_screen*,pipe_format,unsigned,unsigned,unsigned,unsigned);};
struct pipe_context {pipe_screen*screen;};struct Device {pipe_context*pipe;};
struct RenderTargetView;
struct Resource {Device*owner_device;void*presentation;unsigned bind_flags,Format,logical_bytes;pipe_resource*resource;RenderTargetView*first_presentation_rtv;};
struct RenderTargetView {pipe_surface surface;Resource*owner_resource;RenderTargetView*next_presentation;UINT buffer_first_element,buffer_num_elements;};
struct Create {Resource*hDrvResource;unsigned Format,ResourceDimension;struct {UINT FirstElement,NumElements;}Buffer;
 struct {UINT MipSlice,FirstArraySlice,ArraySize;}Tex1D,Tex2D,TexCube;struct {UINT MipSlice,FirstW,WSize;}Tex3D;};
static Device*CastDevice(Device*d){return d;}static Resource*CastResource(Resource*r){return r;}
static RenderTargetView*CastRenderTargetView(RenderTargetView*v){return v;}
static pipe_resource*CastPipeResource(Resource*r){return r->resource;}
static bool AgxD3d10FormatViewCompatible(unsigned r,unsigned v,bool,bool){return r==v;}
static pipe_format AgxD3d10PresentedStorageFormat(unsigned s,unsigned v){return s==RGBA8&&v==FP16?SRGB8:NONE;}
static unsigned Receipts;
static void AgxD3d10WindowsDiagnostic(const char*stage,int,const UINT*,UINT){if(!strcmp(stage,"measure-presented-target"))++Receipts;}
static pipe_format FormatTranslate(unsigned f,bool){return (pipe_format)f;}
static pipe_format AgxD3d10LoweredTextureFormat(unsigned){return NONE;}
static unsigned util_format_get_blocksize(pipe_format){return 4;}
static unsigned util_format_get_blockwidth(pipe_format){return 1;}
static unsigned util_format_get_blockheight(pipe_format){return 1;}
static bool util_format_is_depth_or_stencil(pipe_format){return false;}
static int error;
static void SetError(Device*,int e){error=e;}
static void pipe_resource_reference(pipe_resource**dst,pipe_resource*src){if(*dst)--(*dst)->refs;*dst=src;if(src)++src->refs;}
static bool supported(pipe_screen*,pipe_format f,unsigned,unsigned,unsigned,unsigned){return f!=NONE;}
'''


class BufferRtv(unittest.TestCase):
    def test_actual_create_typed_buffer_view_range(self):
        compile_run(PREFIX + 'static void create(Device*hDevice,const Create*pCreateRenderTargetView,RenderTargetView*hRenderTargetView)\n' + body(projected('OutputMerger.cpp'),'CreateRenderTargetView') + r'''
int main(){pipe_screen s={supported};pipe_context p={&s};Device d={&p};pipe_resource b={PIPE_BUFFER,1024,1};
 Resource r={&d,nullptr,1,DXGI_FORMAT_UNKNOWN,1024,&b,nullptr};RenderTargetView v={};Create a={};
 a.hDrvResource=&r;a.Format=R32F;a.ResourceDimension=D3D10DDIRESOURCE_BUFFER;a.Buffer={7,13};
 create(&d,&a,&v);assert(!error && b.refs==2 && v.surface.texture==&b);
 assert(v.buffer_first_element==7 && v.buffer_num_elements==13);
 pipe_resource_reference(&v.surface.texture,nullptr);
 for(auto range: {UINT64(0),UINT64(1)<<32, (UINT64(250)<<32)|7, (UINT64(~0u)<<32)|2}){
  a.Buffer.FirstElement=range>>32;a.Buffer.NumElements=range;error=0;
  create(&d,&a,&v);assert(error && b.refs==1);
 }
 /* DWM renders into an opened half-float swap chain buffer: refusing the view
  * removed its device. The storage is sRGB-encoded 8-bit, so the view encodes.
  * The creator's own buffer and ordinary textures keep the strict rule. */
 pipe_resource t={PIPE_TEXTURE_2D,64,1};a.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
 a.Format=FP16;a.Tex2D={0,0,1};
 Resource opened={&d,&t,1,RGBA8,0,&t,nullptr};a.hDrvResource=&opened;
 RenderTargetView o={};error=0;create(&d,&a,&o);
 assert(!error && Receipts==1 && o.surface.format==SRGB8 && opened.first_presentation_rtv==&o);
 pipe_resource_reference(&o.surface.texture,nullptr);
 Resource own={&d,&t,1|D3D10_DDI_BIND_PRESENT,RGBA8,0,&t,nullptr};a.hDrvResource=&own;
 error=0;create(&d,&a,&o);assert(error);
 Resource plain={&d,nullptr,1,RGBA8,0,&t,nullptr};a.hDrvResource=&plain;
 error=0;create(&d,&a,&o);assert(error && Receipts==1);
}
''')

if __name__ == '__main__': unittest.main()
