"""Wom1GdiAccel: the surfaces of GDI hardware acceleration (KMD side).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- switch off, anything differs from the driver before it: a caps bit, a size,
  a resource blob, a refusal;
- a window's GDI texture taken for the shared primary, so that it fills the
  scan-out reserve or is offered to the display;
- a CPU-visible GDI surface placed in the CPU-visible pool segment, where its
  first CPU lock is a bugcheck 0x7E in VIDMM_GLOBAL::Rotate;
- a surface that D3D12 or the Mesa layout check cannot open (odd height);
- memory no GPU page can map (EXISTINGSYSMEM) accepted and then drawn as a
  hole;
- caps published while the command DDI behind them does not exist.
The production functions are executed on the host.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from test_g4_segment_placement_replay import SHIM, allocation_body
from test_present_staging_surface import (DESCRIBE_SHIM, RENDER, check_start_switch,
                                          function, run_c)

DESCRIBE_CASES = r'''
static ADMISSION_CONTEXT adapter;
static ADMISSION_ALLOCATION_DESCRIPTION d;
static ADMISSION_PRESENT_RESOURCE_DATA r;
static D3DKMDT_GDISURFACEDATA g;
static UINT sized;
/* As dxgkrnl calls: ask for the sizes, then hand over buffers of that size. */
static NTSTATUS describe(UINT type,UINT format,UINT w,UINT h){
 DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA a={0};NTSTATUS s;
 D3DKMDT_GDISURFACEDATA before={w,h,format,type,{0},0x12345678};
 g=before;memset(&d,0xa5,sizeof(d));memset(&r,0xa5,sizeof(r));
 a.StandardAllocationType=4;a.pCreateGdiSurfaceData=&g;
 s=AdmissionDdiGetStandardAllocationDriverData(&adapter,&a);
 assert(!memcmp(&g,&before,sizeof(g))); /* sizing writes no creation data */
 if(s<0)return s;
 assert(a.AllocationPrivateDriverDataSize==sizeof(d));
 sized=a.ResourcePrivateDriverDataSize;
 a.pAllocationPrivateDriverData=&d;
 if(sized)a.pResourcePrivateDriverData=&r;
 s=AdmissionDdiGetStandardAllocationDriverData(&adapter,&a);
 if(s>=0)assert(a.ResourcePrivateDriverDataSize==sized && g.Pitch==d.Pitch);
 return s;
}
int main(void){
 static const struct {UINT Type,Format,Dxgi,Cpu,Bpp;} good[]={
  {1,21,87,0,4},{1,22,88,0,4},{1,32,28,0,4},{1,33,28,0,4},
  {3,21,87,0,4},{3,22,88,0,4},{3,28,65,0,1},{4,28,65,0,1},
  {2,21,87,1,4},{2,22,88,1,4},{2,28,65,1,1}};
 ADMISSION_ALLOCATION_DESCRIPTION off;
 for(unsigned i=0;i<sizeof(good)/sizeof(good[0]);++i)
 for(UINT h=1;h<=601;h+=200){
  adapter.GdiAccel=0;
  assert(describe(good[i].Type,good[i].Format,801,h)==0);
  assert(!sized && r.Magic==0xa5a5a5a5u && d.Size==(uint64_t)d.Pitch*h);
  off=d;
  adapter.GdiAccel=1;
  assert(describe(good[i].Type,good[i].Format,801,h)==0);
  assert(sized==sizeof(r) && AdmissionPresentResourceDataValid(&r) && r.Version==4u);
  assert(r.Flags==(ADMISSION_PRESENT_RESOURCE_GDI|
                   (good[i].Cpu?0u:ADMISSION_PRESENT_RESOURCE_POOL)));
  assert(r.Format==good[i].Dxgi && d.CpuVisible==good[i].Cpu && d.BytesPerPixel==good[i].Bpp);
  assert(!(d.Pitch&15u) && !(d.Size&127u) && d.Size-off.Size<128u);
  assert(AdmissionAllocationDescriptionValid(&d));
  off.Size=d.Size;assert(!memcmp(&off,&d,sizeof(d))); /* nothing else moved */
 }
 assert(!gdi_refused && gdi_described==4*sizeof(good)/sizeof(good[0]) && gdi_type==2);
 /* scattered system pages: refused in both phases, before any size is given */
 assert(describe(5,21,800,600)==STATUS_NO_MEMORY && gdi_refused==1 && gdi_type==5);
 adapter.GdiAccel=0;assert(describe(5,21,800,600)==0);adapter.GdiAccel=1;
 /* reserved, cross-adapter and unknown formats stay refused */
 assert(describe(6,21,8,8)==STATUS_INVALID_PARAMETER);
 assert(describe(7,21,8,8)==STATUS_INVALID_PARAMETER);
 assert(describe(1,23,8,8)==STATUS_INVALID_PARAMETER);
 {
  /* another standard allocation is as before: no resource data, none taken */
  D3DKMDT_SHAREDPRIMARYSURFACEDATA p={2560,1600,21,0};
  DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA a={0};
  a.StandardAllocationType=1;a.pCreateSharedPrimarySurfaceData=&p;
  a.pAllocationPrivateDriverData=&d;a.AllocationPrivateDriverDataSize=sizeof(d);
  assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==0);
  assert(!a.ResourcePrivateDriverDataSize);
  a.pResourcePrivateDriverData=&r;
  assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==STATUS_INVALID_PARAMETER);
  /* a GDI surface whose caller gives no room for the resource data */
  a.StandardAllocationType=4;a.pCreateGdiSurfaceData=&g;g.Type=1;g.Format=21;
  g.Width=g.Height=8;g.Flags.Value=0;
  a.AllocationPrivateDriverDataSize=sizeof(d);a.pResourcePrivateDriverData=NULL;
  assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==STATUS_BUFFER_TOO_SMALL);
 }
 /* the flag combinations no creator may ask for */
 r.Magic=ADMISSION_PRESENT_RESOURCE_MAGIC;r.Version=4;r.Bytes=sizeof(r);r.Format=87;
 r.RefreshNumerator=r.RefreshDenominator=0;
 for(unsigned f=0;f<32;++f){r.Flags=f;
  assert(AdmissionPresentResourceDataValid(&r)==(f<16&&!((f&1)&&(f&4))&&!((f&8)&&(f&3))));}
 return 0;
}
'''

PLACEMENT_CASES = r'''
int main(void) {
  ADMISSION_CONTEXT ctx = {1, 0, 0, 0};
  INPUT in = {0, 0, 1920u * 1080u * 4u};
  ADMISSION_PRESENT_RESOURCE_DATA resource = {0};
  DXGK_ALLOCATIONINFO info = {0};
  DXGKARG_CREATEALLOCATION args = {1, &info, sizeof(resource), &resource, 0};
  ADMISSION_ALLOCATION_HANDLE *handle;
#define MAKE() (memset(&info, 0, sizeof(info)), info.pPrivateDriverData = &in, \
  info.PrivateDriverDataSize = sizeof(in), replay_gdi_created = 0, \
  assert(AdmissionCreateAllocationImpl(&ctx, &args) == STATUS_SUCCESS), handle = info.hAllocation)
  replay_resource_valid = 1; replay_pool_present = 1;
  /* A window's texture: the pool alone, reached by GPU VA, never scanned out,
   * counted neither as a render target nor in the scan-out reserve. */
  resource.Flags = ADMISSION_PRESENT_RESOURCE_GDI | ADMISSION_PRESENT_RESOURCE_POOL;
  MAKE();
  assert(info.PreferredSegment.SegmentId0 == 3u && !info.PreferredSegment.SegmentId1);
  assert(info.SupportedReadSegmentSet == 4u && info.SupportedWriteSegmentSet == 4u);
  assert(!info.FlagsWddm2.AccessedPhysically && !info.FlagsWddm2.CpuVisible);
  assert(!handle->ScanoutCapable && !handle->NativeLayout && handle->GdiType == 1u);
  assert(handle->PoolReserved == info.Size && !replay_target_pool && !replay_charge_calls);
  assert(replay_gdi_created == 1 && replay_gdi_segment == 3u && replay_gdi_bytes == info.Size);
  free(handle);
  /* No memory in the pool: segment 2, still by GPU VA, still not scanned out. */
  replay_reserve_fail = 1;
  MAKE();
  assert(info.SupportedWriteSegmentSet == 2u && !info.FlagsWddm2.AccessedPhysically);
  assert(!handle->ScanoutCapable && replay_gdi_segment == 2u && !replay_target_fallback);
  assert(replay_charge_calls == 1);
  free(handle);
  replay_reserve_fail = 0; replay_reserved = 0;
  /* The staging surface the CPU locks: the aperture alone (never segment 3),
   * mapped page by page, no reservation. */
  resource.Flags = ADMISSION_PRESENT_RESOURCE_GDI; in.CpuVisible = 1;
  MAKE();
  assert(info.PreferredSegment.SegmentId0 == 1u && !info.PreferredSegment.SegmentId1);
  assert(info.SupportedReadSegmentSet == 1u && info.SupportedWriteSegmentSet == 1u);
  assert(info.FlagsWddm2.CpuVisible && !info.FlagsWddm2.AccessedPhysically);
  assert(!replay_reserved && !(info.Size & 0xffffu) && replay_gdi_segment == 1u);
  free(handle);
  /* The shared primary (no resource data) keeps its place and its display. */
  args.pPrivateDriverData = NULL; args.PrivateDriverDataSize = 0; in.CpuVisible = 0;
  MAKE();
  assert(info.SupportedWriteSegmentSet == 2u && info.FlagsWddm2.AccessedPhysically);
  assert(handle->ScanoutCapable && !handle->GdiType && !replay_gdi_created);
  free(handle);
  return 0;
}
'''

CAPS = r'''
#include <assert.h>
#include <string.h>
typedef void VOID;typedef unsigned UINT;
#define C_ASSERT(x) _Static_assert(x,#x)
#define ADMISSION_PRESENTATION_MAX_EXTENT 8192u
#define ADMISSION_ALLOCATION_PITCH_ALIGNMENT 16u
%s
%s
int main(void){DXGK_PRESENTATIONCAPS c;c.Value=0;AdmissionGdiAccelCaps(&c);
 assert(sizeof(c)==4);
 assert(c.Value==((1u<<2)|(0x1fu<<3)|(4u<<10)|(2u<<14)|(2u<<17)|(3u<<24)|(1u<<29)));
 return 0;}
'''


OPENERS = r'''
#include <cassert>
#include <cstring>
#include <initializer_list>
using UINT=unsigned;using BOOLEAN=int;using BOOL=int;using D3DDDIFORMAT=unsigned;
#define TRUE 1
#define FALSE 0
#define DXGI_FORMAT_B8G8R8A8_UNORM 87u
#define DXGI_FORMAT_B8G8R8A8_UNORM_SRGB 91u
#define DXGI_FORMAT_B8G8R8X8_UNORM 88u
#define DXGI_FORMAT_R8G8B8A8_UNORM 28u
#define DXGI_FORMAT_A8_UNORM 65u
#define D3DKMDT_GDISURFACE_TEXTURE 1u
#define D3DDDIFMT_A8R8G8B8 21u
#define D3DDDIFMT_X8R8G8B8 22u
#define D3DDDIFMT_A8B8G8R8 32u
#define D3DDDIFMT_X8B8G8R8 33u
typedef enum {AgxWin32AsahiLinearFormatNone,AgxWin32AsahiLinearFormatBgra8Unorm,
 AgxWin32AsahiLinearFormatRgba8Unorm} AGX_WIN32_ASAHI_LINEAR_FORMAT;
#include "agx_d3d12_shared_open.h"
'''
OPENER_CASES = r'''
int main(){
 for(unsigned f:{21u,22u,32u,33u}) for(unsigned h:{1u,3u,767u,1600u}) for(unsigned w:{1u,801u,2560u}){
  ADMISSION_ALLOCATION_DESCRIPTION d;ADMISSION_PRESENT_RESOURCE_DATA r;
  AgxD3d12SharedDescription out;AGX_WIN32_ASAHI_LINEAR_FORMAT linear;
  assert(AdmissionAllocationDescribe(w,h,4,1,f,0,&d) && AdmissionGdiSurfaceResource(&d,&r));
  /* D3D12, then D3D11 (DWM): the storage of the format the resource names */
  assert(AgxD3d12DecodeShared(&r,sizeof(r),&d,sizeof(d),&out));
  assert(out.Format==r.Format && out.Pitch==d.Pitch && out.Bytes==d.Size);
  assert(AdmissionUmdSharedFormatStorage(r.Format,d.Format));
  assert(presentation_linear_format(d.Format,&linear));
  assert(linear==(f<32?AgxWin32AsahiLinearFormatBgra8Unorm:AgxWin32AsahiLinearFormatRgba8Unorm));
  /* the Mesa layout of a linear texture ends on a 128-byte line */
  assert(((unsigned long long)d.Pitch*h+127&~127ull)<=d.Size);
  /* red and blue are never confused, nor an X8 storage taken without the flag */
  ADMISSION_PRESENT_RESOURCE_DATA bad=r;bad.Format=f<32?28u:87u;
  assert(!AgxD3d12DecodeShared(&bad,sizeof(bad),&d,sizeof(d),&out));
  assert(!AdmissionUmdSharedFormatStorage(bad.Format,d.Format));
  bad=r;bad.Flags&=~ADMISSION_PRESENT_RESOURCE_GDI;
  assert(AgxD3d12DecodeShared(&bad,sizeof(bad),&d,sizeof(d),&out)==(f==21||f==32));
 }
}
'''


class GdiAccelSurfaces(unittest.TestCase):
    def test_every_window_texture_opens_in_d3d11_and_d3d12(self):
        agx = RENDER.parent
        text = (OPENERS +
                function((RENDER / 'umd/src/umd.c').read_text(),
                         'AdmissionUmdSharedFormatStorage') +
                function((agx / 'mesa/winsys/agx_d3d10_windows.cpp').read_text(),
                         'presentation_linear_format') + OPENER_CASES)
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / 'case.cpp', Path(tmp) / 'case'
            source.write_text(text)
            object_ = Path(tmp) / 'allocation.o'
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-c',
                            '-I', str(RENDER / 'include'),
                            str(RENDER / 'src/render_allocation.c'), '-o', str(object_)],
                           check=True)
            built = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                    '-Wno-parentheses', '-fsanitize=address,undefined',
                                    '-I', str(RENDER / 'include'), '-I', str(agx / 'd3d12'),
                                    str(source), str(object_), '-o', str(binary)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stderr)

    def test_surfaces_are_described_for_every_opener(self):
        source = (RENDER / 'src/allocation_windows.c').read_text()
        body = ''.join(function(source, name) for name in (
            'AdmissionFormatBytesPerPixel', 'AdmissionSurfaceTypeSupported',
            'AdmissionGetStandardAllocationDriverDataImpl',
            'AdmissionDdiGetStandardAllocationDriverData'))
        run_c(self, DESCRIBE_SHIM + body + DESCRIBE_CASES, 'render_allocation.c')

    def test_surfaces_lie_where_gpu_and_cpu_reach_them(self):
        run_c(self, SHIM + allocation_body() + PLACEMENT_CASES)

    def test_switch_is_exact_one_and_needs_the_command_ddi(self):
        check_start_switch(self, 'GdiAccelRequested', 'Wom1GdiAccel')
        header = (RENDER / 'include/render_admission.h').read_text()
        self.assertIn('#define ADMISSION_GDI_RENDER_IMPLEMENTED ', header)
        self.assertIn('Context->GdiAccelRequested && ADMISSION_GDI_RENDER_IMPLEMENTED != 0;',
                      (RENDER / 'src/pool_windows.c').read_text())

    def test_caps_are_one_contract_and_absent_without_the_switch(self):
        source = (RENDER / 'src/lifecycle.c').read_text()
        self.assertEqual(source.count('PresentationCaps'), 2)  # a comment, one use
        self.assertRegex(source, r'if \(context->GdiAccel\)\n\s+'
                                 r'AdmissionGdiAccelCaps\(&caps->PresentationCaps\);')
        # Bit positions of the pinned WDK (d3dkmddi.h DXGK_PRESENTATIONCAPS).
        bits = [('NoScreenToScreenBlt', 1), ('NoOverlapScreenBlt', 1),
                ('SupportKernelModeCommandBuffer', 1), ('NoSameBitmapAlphaBlend', 1),
                ('NoSameBitmapStretchBlt', 1), ('NoSameBitmapTransparentBlt', 1),
                ('NoSameBitmapOverlappedAlphaBlend', 1),
                ('NoSameBitmapOverlappedStretchBlt', 1), ('DriverSupportsCddDwmInterop', 1),
                ('Reserved0', 1), ('AlignmentShift', 4), ('MaxTextureWidthShift', 3),
                ('MaxTextureHeightShift', 3), ('SupportAllBltRops', 1),
                ('SupportMirrorStretchBlt', 1), ('SupportMonoStretchBltModes', 1),
                ('StagingRectStartPitchAligned', 1), ('NoSameBitmapBitBlt', 1),
                ('NoSameBitmapOverlappedBitBlt', 1), ('Reserved1', 1),
                ('NoTempSurfaceForClearTypeBlend', 1), ('SupportSoftwareDeviceBitmaps', 1),
                ('NoCacheCoherentApertureMemory', 1), ('SupportLinearHeap', 1), ('Reserved', 1)]
        caps = 'typedef union {struct {%s};UINT Value;} DXGK_PRESENTATIONCAPS;' % ''.join(
            f'UINT {name}:{width};' for name, width in bits)
        run_c(self, CAPS % (caps, function(source, 'AdmissionGdiAccelCaps')))


if __name__ == '__main__':
    unittest.main()
