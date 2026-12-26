"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

The window surface of a half-float or 10-bit blt swap chain has 8-bit storage,
and the frontend remembered only the storage's format: UpdateSubresource then
copied the caller's 8-byte or 10:10:10:2 pixels as if they were BGRA8. Runs the
shipped function with Mesa's own format conversion: half float is linear and is
stored sRGB-encoded and clamped, 10-bit keeps its values, red and blue do not
swap, a box touches only its pixels, and every other resource, a back buffer
that has its own half-float texture included, still gets the bytes unchanged.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_d3d10_copy_bc_reinterpret import SCRIPT, function

LOCAL = Path(os.environ.get('AGX_LOCAL_TREE') or Path(__file__).resolve().parents[1] / '.local')
MESA = LOCAL / 'reference/mesa/src'
GENERATED = LOCAL / 'c15-core353-build1466-result/native-output/generated/src'
FLAGS = ['-w', '-O1', '-DNDEBUG', '-DHAVE_PTHREAD', '-DHAVE_STRUCT_TIMESPEC'] + [
    '-I%s' % p for p in (MESA.parent / 'include', MESA, MESA / 'util', MESA / 'util/format',
                         MESA / 'gallium/include', GENERATED, GENERATED / 'util', GENERATED / 'util/format')]
SOURCES = [MESA / 'util/format' / ('u_format%s.c' % s) for s in (
    '', '_bptc', '_etc', '_fxt1', '_latc', '_other', '_rgtc', '_s3tc', '_unpack_neon', '_yuv', '_zs')] + [
    MESA / 'c11/impl/threads_posix.c', MESA / 'c11/impl/time.c', MESA / 'util/rgtc.c', MESA / 'util/softfloat.c', MESA / 'util/half_float.c',
    GENERATED / 'util/format/u_format_table.c', GENERATED / 'util/format_srgb.c']

SHIM = r'''
#undef NDEBUG
#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include "pipe/p_defines.h"
#include "util/format/u_format.h"
#include "util/u_math.h"
#include "util/half_float.h"
using UINT=unsigned;using LONG=int;using ULONG=unsigned;using ULONGLONG=unsigned long long;using HRESULT=int;
#define S_OK 0
#define E_NOTIMPL 1
#define E_INVALIDARG 2
#define E_OUTOFMEMORY 3
#define __in_opt
enum DXGI_FORMAT {DXGI_FORMAT_UNKNOWN,DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM,
 DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8X8_UNORM_SRGB,DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB};
static pipe_format FormatTranslate(DXGI_FORMAT,bool){return PIPE_FORMAT_B8G8R8X8_UNORM;}
static LONG InterlockedIncrement(volatile LONG *v){return ++*v;}
static unsigned Receipts;static int Error;
static void AgxD3d10WindowsDiagnostic(const char *s,HRESULT,const UINT *,UINT){assert(!strcmp(s,"measure-window-surface-upload"));++Receipts;}
struct pipe_resource {pipe_format format;pipe_texture_target target;unsigned width0,height0,depth0,array_size,last_level;};
struct pipe_box {int x,y,z,width,height,depth;};
struct pipe_transfer {unsigned stride,layer_stride;};
static uint8_t Memory[8*8*8];static pipe_transfer Transfer;
static void *map(struct pipe_context *,pipe_resource *r,unsigned,unsigned,const pipe_box *b,pipe_transfer **t){
 const unsigned texel=util_format_get_blocksize(r->format);
 Transfer={r->width0*texel,0};*t=&Transfer;return Memory+b->y*Transfer.stride+b->x*texel;}
struct pipe_context {void *(*texture_map)(pipe_context *,pipe_resource *,unsigned,unsigned,const pipe_box *,pipe_transfer **);decltype(texture_map) buffer_map;};
static void pipe_buffer_unmap(pipe_context *,pipe_transfer *){}
static void pipe_texture_unmap(pipe_context *,pipe_transfer *){}
struct Device {pipe_context *pipe;int windows;};
struct Resource {DXGI_FORMAT Format;DXGI_FORMAT runtime_format;void *presentation;pipe_resource *resource;Device *owner_device;ULONGLONG owner_cookie;ULONG device_generation;};
struct D3D10_DDI_BOX {int left,top,front,right,bottom,back;};
using D3D10DDI_HDEVICE=Device *;using D3D10DDI_HRESOURCE=Resource *;
static Device *CastDevice(Device *d){return d;}static Resource *CastResource(Resource *r){return r;}
static bool CheckPredicate(Device *){return true;}
static bool AgxD3d10WindowsIdentity(int,ULONGLONG *o,ULONG *g){*o=5;*g=6;return true;}
static void SetError(Device *,HRESULT e){Error=e;}
static pipe_format AgxD3d10ClientFormat(const Resource *){return PIPE_FORMAT_NONE;}
'''

MAIN = r'''
static bool is(unsigned x,unsigned y,uint8_t b,uint8_t g,uint8_t r,uint8_t a){
 const uint8_t *p=Memory+y*32+x*4;return p[0]==b&&p[1]==g&&p[2]==r&&p[3]==a;}
int main(){
 pipe_context pipe={map,map};Device device={&pipe,0};int token;
 pipe_resource storage={PIPE_FORMAT_B8G8R8A8_UNORM,PIPE_TEXTURE_2D,8,8,1,1,0};
 Resource surface={DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT,&token,&storage,&device,5,6};
 const auto h=_mesa_float_to_half;
 const uint16_t half[2][4]={{h(0.5f),h(0.0f),h(1.0f),h(1.0f)},{h(0.2140f),h(4.0f),h(-1.0f),h(0.5f)}};
 const D3D10_DDI_BOX box={2,3,0,4,4,1};
 memset(Memory,0xcd,sizeof(Memory));
 ResourceUpdateSubResourceUP(&device,&surface,0,&box,half,sizeof(half),0);
 assert(!Error&&is(2,3,255,0,188,255)&&is(3,3,0,255,127,128));
 assert(is(1,3,0xcd,0xcd,0xcd,0xcd)&&is(4,3,0xcd,0xcd,0xcd,0xcd)&&is(2,2,0xcd,0xcd,0xcd,0xcd)&&is(2,4,0xcd,0xcd,0xcd,0xcd));
 ResourceUpdateSubResourceUP(&device,&surface,0,&box,half,sizeof(half),0);
 assert(Receipts==1); /* the first only */
 surface.runtime_format=DXGI_FORMAT_R10G10B10A2_UNORM;
 const uint32_t ten[2]={1023u|0u<<10|514u<<20|3u<<30,0u|1023u<<10|0u<<20|0u<<30};
 ResourceUpdateSubResourceUP(&device,&surface,0,&box,ten,sizeof(ten),0);
 assert(!Error&&is(2,3,128,0,255,255)&&is(3,3,0,255,0,0)&&is(4,3,0xcd,0xcd,0xcd,0xcd));
 /* the same bytes: X8 and sRGB surfaces, an opened buffer, an ordinary texture */
 const uint8_t raw[8]={1,2,3,4,5,6,7,8};
 for(DXGI_FORMAT f : {DXGI_FORMAT_B8G8R8X8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,DXGI_FORMAT_UNKNOWN}){
  surface.runtime_format=f;memset(Memory,0,sizeof(Memory));
  ResourceUpdateSubResourceUP(&device,&surface,0,&box,raw,sizeof(raw),0);
  assert(!Error&&is(2,3,1,2,3,4)&&is(3,3,5,6,7,8));}
 /* a half-float back buffer draws into its own half-float texture */
 pipe_resource wide={PIPE_FORMAT_R16G16B16A16_FLOAT,PIPE_TEXTURE_2D,8,8,1,1,0};
 Resource back={DXGI_FORMAT_R16G16B16A16_FLOAT,DXGI_FORMAT_UNKNOWN,&token,&wide,&device,5,6};
 ResourceUpdateSubResourceUP(&device,&back,0,&box,half,sizeof(half),0);
 assert(!Error&&!memcmp(Memory+3*64+2*8,half,sizeof(half)));
 assert(Receipts==1);
}
'''


class WindowSurfaceUpload(unittest.TestCase):
    def test_update_converts_to_the_storage(self):
        missing = [str(p) for p in SOURCES if not p.exists()]
        if missing:
            self.skipTest('no Mesa format tables: ' + missing[0])
        text = SCRIPT.read_text()
        start = text.index('extern "C" enum pipe_format\nAgxD3d10PresentedStorageFormat(')
        storage = text[start:text.index('\n}\n', start) + 3]
        marker = "'ResourceUpdateSubResourceUP','''"
        body = text[text.index(marker) + len(marker):]
        update = ('static void ResourceUpdateSubResourceUP(D3D10DDI_HDEVICE hDevice,D3D10DDI_HRESOURCE hDstResource,'
                  'UINT DstSubResource,const D3D10_DDI_BOX *pDstBox,const void *pSysMemUP,UINT RowPitch,UINT DepthPitch){\n'
                  + body[:body.index("''')")] + '\n}\n')
        with tempfile.TemporaryDirectory(prefix='window-surface-upload-') as tmp:
            source = Path(tmp) / 'upload.cpp'
            source.write_text(SHIM + storage + function(text, 'AgxD3d10CopyExtent')
                              + function(text, 'AgxD3d10WindowSurfaceUpload') + update + MAIN)
            objects = []
            for path in SOURCES:
                objects.append(str(Path(tmp) / (path.stem + '.o')))
                subprocess.run([os.environ.get('CC', 'clang'), '-c', *FLAGS, str(path), '-o', objects[-1]], check=True)
            exe = str(Path(tmp) / 'upload')
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', *FLAGS, str(source), *objects,
                            '-o', exe], check=True)
            subprocess.run([exe], check=True, timeout=10)

    def test_only_window_surfaces_carry_the_runtime_format(self):
        """An own back buffer (PRESENT) must not: its storage is not converted here."""
        self.assertEqual(re.findall(r'if \((.*)\)\n\s+pResource->runtime_format = pCreateResource->Format;',
                                    SCRIPT.read_text()),
                         ['!(pCreateResource->BindFlags & D3D10_DDI_BIND_PRESENT)'])


if __name__ == '__main__':
    unittest.main()
