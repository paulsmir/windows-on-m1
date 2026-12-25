"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A D3D10/11 blt-model swap chain with 4x samples was refused with E_INVALIDARG:
the frontend answered no 2x/4x quality levels, and a multisampled back buffer
had no storage. Invariants, on the shipped winsys functions: 2x/4x are reported
unless APPLE_AGX_D3D_MSAA_CAPS=0; only an unshared BIND_PRESENT render
target takes the multisampled path, also as the primary of exclusive full screen
(refused before, which lost the device); BltDXGI reads the multisampled
texture (the resolve, conversion and stretch are one blit, straight into the
destination); a single-sampled back buffer is blitted exactly as before.

Leaving exclusive full screen lost the device: DXGI copies the 4x back buffer into
the new one with BltDXGI and Flags 0, which the frontend refused (E_NOTIMPL).
Invariant: that copy is one blit between the multisampled textures; a rotation,
unknown flags and unequal multisample counts are still refused.

10-bit and half-float back buffers of D3D10/11 lost the device at creation
(reject-primary). Invariants: they render into their own texture in both present
models; half-float values, which DXGI defines as linear, are sRGB-encoded on the
way into 8 bits and nothing else is; an RGBA8 sRGB buffer is stored as UNORM;
APPLE_AGX_D3D_BACK_BUFFER_FORMATS=0 refuses.
"""
import re
import unittest
from pathlib import Path

from test_d3d10_copy_bc_reinterpret import compile_run

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d10_windows.cpp'
OVERLAY = ROOT / 'drivers/apple-agx/mesa/scripts/build-native-asahi-state.py'
HEADER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d10_windows.h'

SHIM = r'''
#pragma clang diagnostic ignored "-Wmissing-braces"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
using DXGI_FORMAT=unsigned; using UINT=unsigned; using LONG=int; using DWORD=unsigned; using BOOL=int; using HRESULT=int;
#define VOID void
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_INVALIDARG ((int)0x80070057)
static const char *Environment;
static const char *Wide;
static DWORD GetEnvironmentVariableA(const char *name,char *out,DWORD size){
 const char *value=strcmp(name,"APPLE_AGX_D3D_BACK_BUFFER_FORMATS")?Environment:Wide;
 if(!value) return 0; const DWORD n=(DWORD)strlen(value);
 if(n>=size) return n+1; strcpy(out,value);return n;}
static LONG InterlockedCompareExchange(volatile LONG *p,LONG value,LONG expected){
 const LONG old=*p;if(old==expected)*p=value;return old;}
static LONG InterlockedExchange(volatile LONG *p,LONG value){const LONG old=*p;*p=value;return old;}
#define D3D10_DDI_BIND_RENDER_TARGET 32u
#define D3D10_DDI_BIND_SHADER_RESOURCE 8u
#define D3D10_DDI_BIND_PRESENT 128u
#define D3D11_DDI_BIND_UNORDERED_ACCESS 256u
#define D3D10_DDI_RESOURCE_MISC_SHARED 2u
#define ADMISSION_UMD_RESOURCE_MAGIC 1u
enum {DXGI_FORMAT_UNKNOWN=0,DXGI_FORMAT_B8G8R8X8_UNORM=88,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB=93,DXGI_FORMAT_R16G16B16A16_FLOAT=10,DXGI_FORMAT_R10G10B10A2_UNORM=24,DXGI_FORMAT_R8G8B8A8_UNORM=28,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB=29,DXGI_FORMAT_B8G8R8A8_UNORM=87,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB=91};
enum pipe_format : int {PIPE_FORMAT_NONE,PIPE_FORMAT_B8G8R8A8_UNORM,PIPE_FORMAT_R8G8B8A8_UNORM,PIPE_FORMAT_R32_FLOAT,PIPE_FORMAT_R10G10B10A2_UNORM,
 PIPE_FORMAT_R16G16B16A16_FLOAT,PIPE_FORMAT_B8G8R8A8_SRGB,PIPE_FORMAT_R8G8B8A8_SRGB};
enum {PIPE_BIND_RENDER_TARGET=2,PIPE_BIND_SAMPLER_VIEW=8,PIPE_BIND_SHADER_IMAGE=0x8000};
enum {PIPE_MASK_RGBA=15,PIPE_TEX_FILTER_NEAREST=0,PIPE_TEX_FILTER_LINEAR=1};
struct pipe_resource {unsigned width0,height0;enum pipe_format format;unsigned nr_samples;};
struct pipe_box {int x,y,z,width,height,depth;};
struct pipe_blit_info {struct {pipe_resource *resource;unsigned level;pipe_box box;enum pipe_format format;} dst,src;unsigned mask,filter;};
struct pipe_context {void (*blit)(pipe_context *,const pipe_blit_info *);};
struct D3D10DDIARG_CREATERESOURCE {unsigned Format,BindFlags,MiscFlags;struct{unsigned Count,Quality;}SampleDesc;const void *pPrimaryDesc,*pInitialDataUP;};
enum {AgxD3d10DeviceReady=1};
struct AGX_D3D10_WINDOWS_DEVICE {int Stage;pipe_context *Context;};
struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE {AGX_D3D10_WINDOWS_DEVICE *Device;struct{unsigned Magic;}Resource;pipe_resource *RenderResource,*Private;};
struct AGX_D3D10_WINDOWS_BLT_RECT {UINT Left,Top,Right,Bottom;};
static void AdmissionUmdDiagnostic(const char *stage,HRESULT,const UINT *,UINT){assert(!strcmp(stage,"measure-srgb-presentation")||!strcmp(stage,"measure-window-surface")||!strcmp(stage,"measure-uav-presentation"));}
static HRESULT AgxD3d10WindowsFlushStatus(AGX_D3D10_WINDOWS_DEVICE *){return S_OK;}
'''

FRONTEND = r'''
#define E_NOTIMPL ((int)0x80004001)
enum {DXGI_DDI_MODE_ROTATION_IDENTITY=1};
struct Device {AGX_D3D10_WINDOWS_DEVICE *windows;};
struct Resource {Device *owner_device;AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE *presentation;};
struct DXGI_DDI_ARG_BLT {Device *hDevice;Resource *hDstResource;UINT DstSubresource,DstLeft,DstTop,DstRight,DstBottom;
 Resource *hSrcResource;UINT SrcSubresource;struct{UINT Value;}Flags;int Rotate;};
static Device *CastDevice(Device *d){return d;}
static Resource *CastResource(Resource *r){return r;}
static HRESULT
'''

MAIN = r'''
static pipe_blit_info Last; static unsigned Blits;
static void blit(pipe_context *,const pipe_blit_info *i){Last=*i;++Blits;}
static bool admitted(D3D10DDIARG_CREATERESOURCE r,enum pipe_format want=PIPE_FORMAT_NONE){
 enum pipe_format f=PIPE_FORMAT_NONE;const bool ok=presentation_private_format(&r,&f);
 assert(!ok||f==want);return ok;}
int main(){
 D3D10DDIARG_CREATERESOURCE back={DXGI_FORMAT_R8G8B8A8_UNORM,0xa0u,0u,{4u,0u},nullptr,nullptr};
#if defined(CAPS_OFF)
 Environment="0";assert(AgxD3d10WindowsMsaaProbe()==0u);assert(!admitted(back));
 Wide="0";back.SampleDesc.Count=1;
 for(unsigned f : {DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT}){back.Format=f;assert(!admitted(back));}
 back.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;assert(presentation_storage_format(&back)==back.Format);
 return 0;
#elif defined(CAPS_TRACED)
 Environment="20";assert(AgxD3d10WindowsMsaaProbe()==(0x20u|AGX_D3D10_MSAA_TRACE));
#else
 assert(AgxD3d10WindowsMsaaProbe()==0x20u); /* reported, without 2700 receipts per device */
#endif
 assert(admitted(back,PIPE_FORMAT_R8G8B8A8_UNORM));
 back.SampleDesc.Count=2;assert(admitted(back,PIPE_FORMAT_R8G8B8A8_UNORM));
 for(unsigned n : {0u,1u,3u,8u}){back.SampleDesc.Count=n;assert(!admitted(back));}
 back.SampleDesc.Count=4;
 auto r=back;r.Format=DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;assert(admitted(r,PIPE_FORMAT_B8G8R8A8_UNORM));
 r=back;r.Format=DXGI_FORMAT_R10G10B10A2_UNORM;assert(!admitted(r));
 r=back;r.SampleDesc.Quality=1;assert(!admitted(r));
 r=back;r.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;assert(!admitted(r));
 /* exclusive full screen: the back buffer is a primary, its storage resolved */
 r=back;r.pPrimaryDesc=&r;assert(admitted(r,PIPE_FORMAT_R8G8B8A8_UNORM));
 r.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;assert(!admitted(r));
 r=back;r.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;assert(!admitted(r));
 /* RGBA8 sRGB: UNORM storage, and only for a back buffer */
 r=back;r.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;assert(admitted(r,PIPE_FORMAT_R8G8B8A8_UNORM));
 assert(presentation_storage_format(&r)==DXGI_FORMAT_R8G8B8A8_UNORM);
 r.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;assert(presentation_storage_format(&r)==DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
 r=back;assert(presentation_storage_format(&r)==back.Format);
 /* DXGI asks for the window surface of a blt swap chain in the chain's format:
  * 8-bit storage; a wide texture an application renders into is refused still */
 r=back;r.SampleDesc.Count=1;r.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;r.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
 r.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;assert(presentation_storage_format(&r)==DXGI_FORMAT_B8G8R8A8_UNORM);
 r.BindFlags|=D3D10_DDI_BIND_RENDER_TARGET;assert(presentation_storage_format(&r)==r.Format);
 r.Format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;assert(presentation_storage_format(&r)==DXGI_FORMAT_R8G8B8A8_UNORM);
 r.Format=DXGI_FORMAT_B8G8R8X8_UNORM;assert(presentation_storage_format(&r)==DXGI_FORMAT_B8G8R8A8_UNORM);
 r.MiscFlags=0;assert(presentation_storage_format(&r)==r.Format);
 /* a compute shader's back buffer: the allocation contract does not see it */
 r=back;r.BindFlags|=D3D11_DDI_BIND_UNORDERED_ACCESS;assert(presentation_bind_flags(&r)==back.BindFlags);
 assert(presentation_bind_flags(&back)==back.BindFlags);
 /* flip model: a shared primary, one sample */
 r=back;r.SampleDesc.Count=1;r.pPrimaryDesc=&r;r.MiscFlags=0x20002u;
 for(unsigned f : {DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB})
  {r.Format=f;assert(!admitted(r));}
 r.Format=DXGI_FORMAT_R10G10B10A2_UNORM;assert(admitted(r,PIPE_FORMAT_R10G10B10A2_UNORM));
 r.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;assert(admitted(r,PIPE_FORMAT_R16G16B16A16_FLOAT));
 /* written by a compute shader or a copy only: no render target binding */
 for(unsigned bind : {D3D10_DDI_BIND_PRESENT|D3D11_DDI_BIND_UNORDERED_ACCESS,D3D10_DDI_BIND_PRESENT})
  {r.BindFlags=bind;assert(admitted(r,PIPE_FORMAT_R16G16B16A16_FLOAT));}
 /* Asahi cannot write a compressed image, and compresses one without the image bind */
 assert(!(presentation_private_bind(&r) & PIPE_BIND_SHADER_IMAGE));
 for(unsigned bind : {0u,D3D10_DDI_BIND_RENDER_TARGET})
  {r.BindFlags=bind|D3D10_DDI_BIND_PRESENT|D3D11_DDI_BIND_UNORDERED_ACCESS;
   assert(presentation_private_bind(&r)==(PIPE_BIND_RENDER_TARGET|PIPE_BIND_SAMPLER_VIEW|PIPE_BIND_SHADER_IMAGE));}

 pipe_context context={blit};AGX_D3D10_WINDOWS_DEVICE device={AgxD3d10DeviceReady,&context};
 pipe_resource shared={1280,720,PIPE_FORMAT_B8G8R8A8_UNORM,0},single={1280,720,PIPE_FORMAT_R8G8B8A8_UNORM,0},
               samples={1280,720,PIPE_FORMAT_R8G8B8A8_UNORM,4};
 AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE window={&device,{1u},&shared,nullptr},plain={&device,{1u},&single,nullptr},
               msaa={&device,{1u},&single,&samples};
 const AGX_D3D10_WINDOWS_BLT_RECT whole={0,0,1280,720},half={0,0,640,360};
 assert(AgxD3d10WindowsPresentationBlt(&device,&window,&whole,&msaa,nullptr)==S_OK);
 assert(Blits==1&&Last.src.resource==&samples&&Last.dst.resource==&shared);
 assert(Last.src.format==PIPE_FORMAT_R8G8B8A8_UNORM&&Last.dst.format==PIPE_FORMAT_B8G8R8A8_UNORM);
 assert(Last.src.box.width==1280&&Last.dst.box.height==720&&Last.filter==PIPE_TEX_FILTER_NEAREST);
 assert(AgxD3d10WindowsPresentationBlt(&device,&window,&half,&msaa,nullptr)==S_OK);
 assert(Blits==2&&Last.src.resource==&samples&&Last.dst.box.width==640&&Last.filter==PIPE_TEX_FILTER_LINEAR);
 assert(AgxD3d10WindowsPresentationBlt(&device,&window,&whole,&plain,nullptr)==S_OK);
 assert(Blits==3&&Last.src.resource==&single);
 /* leaving exclusive full screen: BltDXGI with Flags 0 into the new 4x back buffer, from the old one or from a primary */
 pipe_resource old={1280,720,PIPE_FORMAT_R8G8B8A8_UNORM,4},two={1280,720,PIPE_FORMAT_R8G8B8A8_UNORM,2};
 AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE before={&device,{1u},&single,&old},other={&device,{1u},&single,&two};
 Device frontend={&device},stranger={&device};
 Resource to={&frontend,&msaa},from={&frontend,&before},primary={&frontend,&plain},foreign={&stranger,&plain},texture={&frontend,nullptr};
 const auto blt=[&](Resource &d,Resource &s,UINT flags,int rotate=DXGI_DDI_MODE_ROTATION_IDENTITY){
  DXGI_DDI_ARG_BLT b={&frontend,&d,0,0,0,1280,720,&s,0,{flags},rotate};return AgxDxgiBltRect(&b,nullptr);};
 assert(blt(to,from,0)==S_OK&&Blits==4&&Last.src.resource==&old&&Last.dst.resource==&samples&&Last.filter==PIPE_TEX_FILTER_NEAREST);
 assert(blt(to,primary,0)==S_OK&&Blits==5&&Last.src.resource==&single&&Last.dst.resource==&samples);
 assert(blt(primary,from,1)==S_OK&&Blits==6&&Last.src.resource==&old&&Last.dst.resource==&single);
 assert(blt(to,primary,1)==E_NOTIMPL); /* nothing to resolve */
 assert(blt(primary,from,1,2)==E_NOTIMPL&&blt(to,from,16)==E_INVALIDARG&&blt(to,to,0)==E_INVALIDARG);
 assert(blt(to,foreign,0)==E_INVALIDARG&&blt(to,texture,0)==E_INVALIDARG&&Blits==6);
 assert(AgxD3d10WindowsPresentationBlt(&device,&msaa,nullptr,&other,nullptr)==E_INVALIDARG&&Blits==6);
 Blits=3;
 presentation_resolve(&context,&msaa);
 assert(Blits==4&&Last.src.resource==&samples&&Last.dst.resource==&single&&Last.dst.box.width==1280);
 /* half-float is linear, the 8-bit formats are encoded; 10 bits are copied */
 pipe_resource bgra={1280,720,PIPE_FORMAT_B8G8R8A8_UNORM,0},half_float={1280,720,PIPE_FORMAT_R16G16B16A16_FLOAT,0},ten={1280,720,PIPE_FORMAT_R10G10B10A2_UNORM,0};
 AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE linear={&device,{1u},&bgra,&half_float},bits={&device,{1u},&bgra,&ten};
 presentation_resolve(&context,&linear);
 assert(Blits==5&&Last.src.format==PIPE_FORMAT_R16G16B16A16_FLOAT&&Last.dst.format==PIPE_FORMAT_B8G8R8A8_SRGB);
 presentation_resolve(&context,&bits);
 assert(Blits==6&&Last.src.format==PIPE_FORMAT_R10G10B10A2_UNORM&&Last.dst.format==PIPE_FORMAT_B8G8R8A8_UNORM);
 assert(AgxD3d10WindowsPresentationBlt(&device,&window,&half,&linear,nullptr)==S_OK);
 assert(Blits==7&&Last.src.resource==&half_float&&Last.dst.format==PIPE_FORMAT_B8G8R8A8_SRGB);
 assert(AgxD3d10WindowsPresentationBlt(&device,&window,&whole,&bits,nullptr)==S_OK);
 assert(Blits==8&&Last.src.resource==&ten&&Last.dst.format==PIPE_FORMAT_B8G8R8A8_UNORM);
 assert(presentation_rendered(&msaa)==&samples&&presentation_rendered(&plain)==&single);
}
'''


class MsaaBackBuffer(unittest.TestCase):
    def test_actual_winsys_functions(self):
        text = WINSYS.read_text()
        defines = '\n'.join(re.findall(r'^#define AGX_D3D10_MSAA_\w+ .*$', HEADER.read_text(), re.M)) + '\n'

        def function(signature):
            m = re.search('^' + signature + r'\(.*?^}\n', text, re.S | re.M)
            self.assertIsNotNone(m, signature)
            return m.group(0)
        source = ''.join(function(s) for s in (
            'UINT AgxD3d10WindowsMsaaProbe', 'static BOOL presentation_pipe_format',
            'static BOOL presentation_convert', 'static BOOL presentation_formats_enabled',
            'static DXGI_FORMAT presentation_window_surface_format',
            'static DXGI_FORMAT presentation_storage_format', 'static UINT presentation_bind_flags',
            'static unsigned presentation_private_bind',
            r'static struct pipe_resource \*presentation_rendered',
            'static BOOL presentation_private_format', 'static void presentation_resolve',
            'static BOOL presentation_blt_box', 'HRESULT AgxD3d10WindowsPresentationBlt',
            'BOOL AgxD3d10WindowsPresentationMultisampled'))
        overlay = OVERLAY.read_text()
        start = overlay.index('AgxDxgiBltRect(DXGI_DDI_ARG_BLT *Blt,\n')
        source += FRONTEND + overlay[start:overlay.index('\n}\n', start) + 3]
        for mode in ('', '#define CAPS_OFF 1\n', '#define CAPS_TRACED 1\n'):
            with self.subTest(mode=mode.strip()):
                compile_run(mode + SHIM + defines + source + MAIN)


if __name__ == '__main__':
    unittest.main()
