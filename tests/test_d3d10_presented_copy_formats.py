"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

DWM opens a half-float or 10-bit swap chain buffer, whose storage is 8-bit, and
may copy it to or from a resource of the swap chain's format. Refused with
E_NOTIMPL, the runtime removes DWM's device (the EXP3280 class). Executes the
shipped format choice: the storage side is read or written sRGB-encoded for
half float and as plain values for 10-bit, the other side is typed (not the
typeless UNORM of the bring-up translation), red and blue never swap, and pairs
without exactly one opened buffer stay refused.
"""
import re
import unittest

from test_d3d10_copy_bc_reinterpret import SCRIPT, compile_run, function

SHIM = r'''
#include <cassert>
#include <cstddef>
using UINT=unsigned;
#define D3D10_DDI_BIND_PRESENT 128u
@@ENUMS@@
struct Resource {DXGI_FORMAT Format;void *presentation;unsigned bind_flags;};
static DXGI_FORMAT AgxD3d10WindowsCastParent(DXGI_FORMAT f,UINT *){switch(f){
 case DXGI_FORMAT_R16G16B16A16_TYPELESS:case DXGI_FORMAT_R16G16B16A16_FLOAT:return DXGI_FORMAT_R16G16B16A16_TYPELESS;
 case DXGI_FORMAT_R10G10B10A2_TYPELESS:case DXGI_FORMAT_R10G10B10A2_UNORM:return DXGI_FORMAT_R10G10B10A2_TYPELESS;
 case DXGI_FORMAT_B8G8R8X8_TYPELESS:case DXGI_FORMAT_B8G8R8X8_UNORM:return DXGI_FORMAT_B8G8R8X8_TYPELESS;
 default:return DXGI_FORMAT_UNKNOWN;}}
static pipe_format FormatTranslate(DXGI_FORMAT,bool){return PIPE_FORMAT_B8G8R8X8_UNORM;}
'''

MAIN = r'''
static pipe_format R,W;static int token;
static bool pair(DXGI_FORMAT s,bool sOpen,DXGI_FORMAT d,bool dOpen){
 Resource a={s,sOpen?&token:nullptr,40},b={d,dOpen?&token:nullptr,40};
 R=W=PIPE_FORMAT_NONE;return AgxD3d10PresentedCopyFormats(&a,&b,&R,&W);}
int main(){
 assert(pair(DXGI_FORMAT_R8G8B8A8_UNORM,true,DXGI_FORMAT_R16G16B16A16_FLOAT,false));
 assert(R==PIPE_FORMAT_R8G8B8A8_SRGB && W==PIPE_FORMAT_R16G16B16A16_FLOAT);
 assert(pair(DXGI_FORMAT_R16G16B16A16_TYPELESS,false,DXGI_FORMAT_B8G8R8A8_UNORM,true));
 assert(R==PIPE_FORMAT_R16G16B16A16_FLOAT && W==PIPE_FORMAT_B8G8R8A8_SRGB);
 assert(pair(DXGI_FORMAT_B8G8R8A8_UNORM,true,DXGI_FORMAT_R10G10B10A2_TYPELESS,false));
 assert(R==PIPE_FORMAT_B8G8R8A8_UNORM && W==PIPE_FORMAT_R10G10B10A2_UNORM);
 assert(pair(DXGI_FORMAT_B8G8R8A8_UNORM,true,DXGI_FORMAT_B8G8R8X8_UNORM,false));
 assert(R==PIPE_FORMAT_B8G8R8A8_UNORM && W==PIPE_FORMAT_B8G8R8A8_UNORM);
 assert(!pair(DXGI_FORMAT_R8G8B8A8_UNORM,true,DXGI_FORMAT_B8G8R8X8_UNORM,false));
 assert(!pair(DXGI_FORMAT_R8G8B8A8_UNORM,false,DXGI_FORMAT_R16G16B16A16_FLOAT,false));
 assert(!pair(DXGI_FORMAT_R8G8B8A8_UNORM,true,DXGI_FORMAT_B8G8R8A8_UNORM,true));
 /* the application's own half-float back buffer (PRESENT) is not an opened one */
 Resource storage={DXGI_FORMAT_R8G8B8A8_UNORM,&token,40},own={DXGI_FORMAT_R16G16B16A16_FLOAT,&token,40|D3D10_DDI_BIND_PRESENT};
 assert(AgxD3d10PresentedCopyFormats(&storage,&own,&R,&W) && W==PIPE_FORMAT_R16G16B16A16_FLOAT);
}
'''


class PresentedCopyFormats(unittest.TestCase):
    def test_actual_format_choice(self):
        text = SCRIPT.read_text()
        start = text.index('extern "C" enum pipe_format\nAgxD3d10PresentedStorageFormat(')
        storage = text[start:text.index('\n}\n', start) + 3]
        code = storage + function(text, 'AgxD3d10PresentedCopyFormats')
        names = lambda p: sorted(set(re.findall(p, SHIM + code + MAIN)))
        enums = ('enum DXGI_FORMAT {%s};\nenum pipe_format {%s};' % (
            ','.join(names(r'DXGI_FORMAT_\w+')), ','.join(names(r'PIPE_FORMAT_\w+'))))
        compile_run(SHIM.replace('@@ENUMS@@', enums) + code + MAIN)


if __name__ == '__main__':
    unittest.main()
