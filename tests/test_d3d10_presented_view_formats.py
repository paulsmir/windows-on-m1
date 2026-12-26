"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP3280: an X8R8G8B8 FLIPEX swapchain (D3D9Ex on D3D12) is presented from
B8G8R8A8 storage; DWM opens the buffer and views it as B8G8R8X8. The frontend
refused that view with E_NOTIMPL, the runtime removed DWM's device on every
composed frame and DWM crashed. Same class as C40 (R10G10B10A2 view, EXP1841).
Executes the shipped view checks and format choice of CreateShaderResourceView:
which view formats presentation storage admits, that an X8 view keeps its X8
format (alpha reads 1), that a half-float view of 8-bit storage decodes it to the
linear values DWM expects, and that ordinary typed textures still refuse casts.
"""
import unittest

from test_d3d10_copy_bc_reinterpret import SCRIPT, compile_run

SHIM = r'''
#include <cassert>
#include <cstring>
#include <vector>
using UINT=unsigned; using UINT64=unsigned long long; using BOOL=int; using HRESULT=int;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_NOTIMPL ((int)0x80004001)
enum DXGI_FORMAT : int {DXGI_FORMAT_UNKNOWN=0,DXGI_FORMAT_R16G16B16A16_FLOAT=10,DXGI_FORMAT_R10G10B10A2_UNORM=24,DXGI_FORMAT_R8G8B8A8_TYPELESS=27,
 DXGI_FORMAT_R8G8B8A8_UNORM=28,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB=29,DXGI_FORMAT_A8_UNORM=65,
 DXGI_FORMAT_B8G8R8A8_UNORM=87,DXGI_FORMAT_B8G8R8X8_UNORM=88,DXGI_FORMAT_B8G8R8A8_TYPELESS=90,
 DXGI_FORMAT_B8G8R8A8_UNORM_SRGB=91,DXGI_FORMAT_B8G8R8X8_TYPELESS=92,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB=93};
/* A pipe format is its DXGI number here; only identity matters. */
enum pipe_format : int {PIPE_FORMAT_NONE=0,PIPE_FORMAT_R8G8B8A8_SRGB=29,PIPE_FORMAT_B8G8R8A8_SRGB=91};
enum {PIPE_BUFFER,PIPE_TEXTURE_1D,PIPE_TEXTURE_1D_ARRAY,PIPE_TEXTURE_2D,PIPE_TEXTURE_2D_ARRAY,
 PIPE_TEXTURE_3D,PIPE_TEXTURE_CUBE,PIPE_TEXTURE_CUBE_ARRAY};
enum {D3D10DDIRESOURCE_BUFFER=1,D3D10DDIRESOURCE_TEXTURE1D,D3D10DDIRESOURCE_TEXTURE2D,
 D3D10DDIRESOURCE_TEXTURE3D,D3D10DDIRESOURCE_TEXTURECUBE};
#define D3D10_DDI_BIND_SHADER_RESOURCE 8u
#define D3D10_DDI_BIND_PRESENT 128u
struct pipe_resource {unsigned target,array_size,width0,height0,depth0;pipe_format format;};
struct pipe_context {int unused;};
struct Device {int unused;};
struct Resource {DXGI_FORMAT Format;pipe_resource *resource;Device *owner_device;bool presentation;
 unsigned bind_flags,MipLevels;UINT64 logical_bytes;};
struct ShaderResourceView {int unused;};
struct pipe_sampler_view {pipe_format format;struct{struct{UINT64 offset,size;}buf;}u;};
struct View {Resource *hDrvResource;UINT ResourceDimension;DXGI_FORMAT Format;
 struct{UINT MostDetailedMip,MipLevels,FirstArraySlice,ArraySize;}Tex1D,Tex2D;
 struct{UINT MostDetailedMip,MipLevels;}Tex3D,TexCube;struct{UINT64 FirstElement,NumElements;}Buffer;};
static Device *CastDevice(Device *d){return d;}
static Resource *CastResource(Resource *r){return r;}
static pipe_resource *CastPipeResource(Resource *r){return r->resource;}
static pipe_context *CastPipeContext(Device *){static pipe_context c;return &c;}
static ShaderResourceView *CastShaderResourceView(ShaderResourceView *v){return v;}
static pipe_format FormatTranslate(DXGI_FORMAT f,bool){return (pipe_format)f;}
static pipe_format AgxD3d10LoweredTextureFormat(DXGI_FORMAT){return PIPE_FORMAT_NONE;}
static unsigned util_format_get_blocksize(pipe_format){return 4;}
static void u_sampler_view_default_template(pipe_sampler_view *d,pipe_resource *,pipe_format f){d->format=f;}
/* the winsys cast-family table's rows used here */
static DXGI_FORMAT AgxD3d10WindowsCastParent(DXGI_FORMAT f,UINT *){
 switch((int)f){case 27:case 28:case 29:return DXGI_FORMAT_R8G8B8A8_TYPELESS;
 case 87:case 90:case 91:return DXGI_FORMAT_B8G8R8A8_TYPELESS;
 case 88:case 92:case 93:return DXGI_FORMAT_B8G8R8X8_TYPELESS;default:return DXGI_FORMAT_UNKNOWN;}}
static int X8View=1; static BOOL AgxD3d10WindowsX8ViewEnabled(){return X8View;}
static HRESULT Error; static unsigned Receipts;
static void SetError(Device *,HRESULT hr){Error=hr;}
static void AgxD3d10WindowsDiagnostic(const char *stage,HRESULT,const UINT *v,UINT n){
 if(!strcmp(stage,"measure-x8-presented-view")){assert(n==4&&v[2]==1280&&v[3]==720);++Receipts;}
 else assert(!strcmp(stage,"reject-d3d10-srv")||!strcmp(stage,"measure-linear-presented-view"));}
'''

MAIN = r'''
static Device device;
/* the created view's format, 0 when refused */
static unsigned view(DXGI_FORMAT storage,DXGI_FORMAT format,bool presentation=true,unsigned bind=0x28){
 pipe_resource texture={PIPE_TEXTURE_2D,1,1280,720,1,(pipe_format)storage};
 Resource resource={storage,&texture,&device,presentation,bind,1,1280*720*4};
 View args={};args.hDrvResource=&resource;args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
 args.Format=format;args.Tex2D={0,1,0,1};
 Error=S_OK;const unsigned created=create(&device,&args,nullptr);
 assert((created==0)==(Error==E_NOTIMPL));return created;
}
int main(){
 /* EXP3280: DWM's bind flags 0x28 (render target, shader resource) */
 assert(view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM)==DXGI_FORMAT_B8G8R8X8_UNORM);
 assert(Receipts==1);
 assert(view(DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB)==DXGI_FORMAT_B8G8R8X8_UNORM_SRGB);
 assert(Receipts==2);
 /* BGRA8 over BGRA8 takes the old way, without a receipt */
 assert(view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM)==DXGI_FORMAT_B8G8R8A8_UNORM);
 /* C40: a 10-bit view reads the 8-bit storage */
 assert(view(DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R10G10B10A2_UNORM)==DXGI_FORMAT_R8G8B8A8_UNORM);
 /* a half-float swap chain: linear for DWM, sRGB-encoded in the storage */
 assert(view(DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
 assert(view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT)==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
 assert(!view(DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT,false));
 /* the window surface of an sRGB blt swap chain has UNORM storage */
 assert(view(DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB)==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
 assert(view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
 assert(!view(DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,false));
 /* red and blue are never swapped by a view, and typed textures refuse casts */
 assert(!view(DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM));
 assert(!view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM));
 assert(!view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM,false));
 assert(Receipts==2);
 X8View=0;assert(!view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM));
 assert(view(DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM));
}
'''


class PresentedViewFormats(unittest.TestCase):
    def test_actual_view_checks(self):
        text = SCRIPT.read_text()
        start = text.index('   Device *windowsDevice=CastDevice(hDevice);\n'
                           '   Resource *windowsResource=CastResource(pCreateSRView->hDrvResource);')
        last = '         PIPE_FORMAT_R8G8B8A8_SRGB:PIPE_FORMAT_B8G8R8A8_SRGB;\n   }\n'
        body = text[start:text.index(last, start) + len(last)]
        self.assertEqual(body.count('SetError(hDevice,E_NOTIMPL);return;'), 1)
        body = body.replace('SetError(hDevice,E_NOTIMPL);return;', 'SetError(hDevice,E_NOTIMPL);return 0;')
        compat = text[text.index('extern "C" BOOL AgxD3d10FormatViewCompatible('):]
        compat = compat[:compat.index('\n}\n') + 3]
        compile_run(SHIM + compat +
                    'static unsigned create(Device *hDevice,const View *pCreateSRView,'
                    'ShaderResourceView *hShaderResourceView){\n' + body +
                    '   (void)pipe;(void)pSRView;\n   u_sampler_view_default_template(&desc,resource,format);\n'
                    '   return (unsigned)desc.format;\n}\n' + MAIN)


if __name__ == '__main__':
    unittest.main()
