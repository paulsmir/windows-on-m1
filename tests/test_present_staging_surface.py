"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Portal 2 in a window (30.0.3119.0): dxgkrnl asks the driver for a standard
allocation of type D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE for every
redirected (blt-model) present, the driver refused the type, and each present
returned STATUS_GRAPHICS_PRESENT_OCCLUDED without a copy: the game ran and
nothing was visible. The tests run the production callbacks and require the
whole path: the surface is described with the pitch win32k will use, placed
where a 16 KiB AGX group can map it, and a blt that cannot be done is refused
by name. What a present without a GPU job does is in
test_apple_agx_render_present_blt.py, the conversion kernel in
test_apple_agx_present_job.py.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from test_g4_segment_placement_replay import SHIM, allocation_body

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'


def function(source, name):
    """The definition of `name`, from its first line to the closing brace."""
    match = re.search(r'^[A-Za-z_][^\n;]*\b%s\(' % re.escape(name), source, re.M)
    while match and source[match.start():].find(';') < source[match.start():].find('{'):
        match = re.compile(r'^[A-Za-z_][^\n;]*\b%s\(' % re.escape(name),
                           re.M).search(source, match.end())
    if not match:
        raise AssertionError('no definition of ' + name)
    position = source.index('{', match.start()) + 1
    depth = 1
    while depth:
        depth += (source[position] == '{') - (source[position] == '}')
        position += 1
    return source[match.start():position] + '\n'


def run_c(case, text, *sources):
    with tempfile.TemporaryDirectory() as tmp:
        program, binary = Path(tmp) / 'case.c', Path(tmp) / 'case'
        program.write_text(text)
        built = subprocess.run(
            [os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra',
             '-Werror', '-Wno-unused-function', '-Wno-unused-variable',
             '-Wno-unused-but-set-variable', '-fsanitize=address,undefined',
             '-I', str(RENDER / 'include'), '-I', str(ROOT / 'drivers/apple-agx/shared/include'),
             str(program), *[str(RENDER / 'src' / s) for s in sources],
             '-o', str(binary)], capture_output=True, text=True)
        case.assertEqual(built.returncode, 0, built.stderr)
        ran = subprocess.run([str(binary)], capture_output=True, text=True)
        case.assertEqual(ran.returncode, 0, ran.stderr)


# The enumerator values are those of the pinned WDK d3dkmdt.h.
DESCRIBE_SHIM = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "render_allocation.h"
#define _Use_decl_annotations_
#define ADMISSION_GPUVA_G1B_PAGE_PROFILE 0
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER ((int32_t)0xc000000d)
#define STATUS_BUFFER_TOO_SMALL ((int32_t)0xc0000023)
#define NT_SUCCESS(s) ((s) >= 0)
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define RtlCopyMemory memcpy
typedef void *HANDLE;
typedef int32_t NTSTATUS;
typedef unsigned UINT, ULONG, *PULONG, D3DDDIFORMAT, D3DKMDT_GDISURFACETYPE;
typedef unsigned char BOOLEAN, *PBOOLEAN;
enum {D3DDDIFMT_A8R8G8B8=21,D3DDDIFMT_X8R8G8B8=22,D3DDDIFMT_A8=28,
 D3DDDIFMT_A8B8G8R8=32,D3DDDIFMT_X8B8G8R8=33};
enum {D3DKMDT_GDISURFACE_TEXTURE=1,D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE=2,
 D3DKMDT_GDISURFACE_STAGING=3,D3DKMDT_GDISURFACE_LOOKUPTABLE=4,
 D3DKMDT_GDISURFACE_EXISTINGSYSMEM=5};
enum {D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE=1,
 D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE=2,
 D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE=3,
 D3DKMDT_STANDARDALLOCATION_GDISURFACE=4};
typedef struct {UINT Width,Height;D3DDDIFORMAT Format;UINT VidPnSourceId;
} D3DKMDT_SHAREDPRIMARYSURFACEDATA;
typedef struct {UINT Width,Height;D3DDDIFORMAT Format;UINT Pitch;} D3DKMDT_SHADOWSURFACEDATA;
typedef struct {UINT Width,Height,Pitch;} D3DKMDT_STAGINGSURFACEDATA;
typedef struct {UINT Width,Height;D3DDDIFORMAT Format;D3DKMDT_GDISURFACETYPE Type;
 struct {UINT Value;} Flags;UINT Pitch;} D3DKMDT_GDISURFACEDATA;
typedef struct {UINT StandardAllocationType;union {
 D3DKMDT_SHAREDPRIMARYSURFACEDATA *pCreateSharedPrimarySurfaceData;
 D3DKMDT_SHADOWSURFACEDATA *pCreateShadowSurfaceData;
 D3DKMDT_STAGINGSURFACEDATA *pCreateStagingSurfaceData;
 D3DKMDT_GDISURFACEDATA *pCreateGdiSurfaceData;};
 void *pAllocationPrivateDriverData;UINT AllocationPrivateDriverDataSize;
 void *pResourcePrivateDriverData;UINT ResourcePrivateDriverDataSize,PhysicalAdapterIndex;
} DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA;
typedef struct {BOOLEAN PresentStagingOff,GdiAccel;} ADMISSION_CONTEXT;
#ifndef ADMISSION_PRESENT_RESOURCE_GDI /* a tree before Wom1GdiAccel */
#define ADMISSION_PRESENT_RESOURCE_GDI 8u
#endif
#define STATUS_NO_MEMORY ((int32_t)0xc0000017)
typedef unsigned long long ULONGLONG;
typedef enum {AdmissionGdiDescribed=1,AdmissionGdiRefused=3} GDI_EVENT;
static unsigned gdi_described,gdi_refused,gdi_type;
static void AdmissionNoteGdiSurface(ADMISSION_CONTEXT *c,GDI_EVENT e,ULONG t,ULONG g,
 ULONGLONG b,NTSTATUS s,const ULONG *d,ULONG n){assert(c->GdiAccel && !g && !b && d && n==6);
 assert(NT_SUCCESS(s)==(e==AdmissionGdiDescribed) && d[4]==(ULONG)s);
 if(e==AdmissionGdiDescribed)++gdi_described;else ++gdi_refused;gdi_type=t;}
static int AdmissionScanoutFormatSupported(ADMISSION_CONTEXT *c,D3DDDIFORMAT f){(void)c;return f==21;}
static int AdmissionScanoutSourceModeSupported(ADMISSION_CONTEXT *c,UINT w,UINT h,UINT p){
 (void)c;return w==2560 && h==1600 && p==10240;}
typedef enum {AdmissionPresentStagingDescribed=1,AdmissionPresentStagingDescribeRefused=2} EVENT;
#define ADMISSION_PRESENT_STAGING_DESCRIBE_TYPE 1u
#define ADMISSION_PRESENT_STAGING_DESCRIBE_DATA 2u
#define ADMISSION_PRESENT_STAGING_DESCRIBE_OFF 3u
static unsigned described,refused,reason,type,width,height;
static void AdmissionNotePresentStaging(ADMISSION_CONTEXT *c,EVENT e,ULONG r,NTSTATUS s,
 const ULONG *d,ULONG n){assert(c && d && n==3 && NT_SUCCESS(s)==(e==1));
 if(e==1)++described;else{++refused;reason=r;}type=d[0];width=d[1];height=d[2];}
'''

DESCRIBE_CASES = r'''
int main(void) {
 ADMISSION_CONTEXT adapter={0};
 ADMISSION_ALLOCATION_DESCRIPTION d;
 D3DKMDT_STAGINGSURFACEDATA staging={1283,720,0x12345678}, before=staging;
 DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA a={0};
 a.StandardAllocationType=3;a.pCreateStagingSurfaceData=&staging;
 /* the sizing call must not write the creation data */
 assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==0);
 assert(a.AllocationPrivateDriverDataSize==48 && !a.ResourcePrivateDriverDataSize);
 assert(!memcmp(&staging,&before,sizeof(staging)));
 a.pAllocationPrivateDriverData=&d;
 assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==0);
 /* the pitch win32k reads with is the pitch the blt writes with */
 assert(staging.Pitch==d.Pitch && d.Pitch==5136 && d.Pitch>=1283*4);
 assert(staging.Width==1283 && staging.Height==720);
 assert(d.Width==1283 && d.Height==720 && d.Size==5136ull*720);
 assert(d.Format==D3DDDIFMT_X8R8G8B8 && d.BytesPerPixel==4 && d.CpuVisible==1);
 assert(AdmissionAllocationDescriptionValid(&d));
#ifdef ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING /* absent in 30.0.3119.0 */
 assert(AdmissionAllocationPresentStaging(&d));
 assert(described==2 && !refused && type==3 && width==1283 && height==720);
 /* bad data is refused and named */
 staging=before;staging.Height=0;
 assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==STATUS_INVALID_PARAMETER);
 assert(refused==1 && reason==ADMISSION_PRESENT_STAGING_DESCRIBE_DATA && staging.Pitch==0x12345678);
 /* a type the driver does not know: refused, by type */
 a.StandardAllocationType=5;
 assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==STATUS_INVALID_PARAMETER);
 assert(refused==2 && reason==ADMISSION_PRESENT_STAGING_DESCRIBE_TYPE && type==5);
 /* the comparison switch restores the refusal */
 staging=before;a.StandardAllocationType=3;adapter.PresentStagingOff=1;
 assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==STATUS_INVALID_PARAMETER);
 assert(refused==3 && reason==ADMISSION_PRESENT_STAGING_DESCRIBE_OFF);
 adapter.PresentStagingOff=0;
 /* the CDD's shadow keeps its own type, so its placement does not change */
 D3DKMDT_SHADOWSURFACEDATA shadow={2560,1600,21,0};
 a.StandardAllocationType=2;a.pCreateShadowSurfaceData=&shadow;
 assert(AdmissionDdiGetStandardAllocationDriverData(&adapter,&a)==0);
 assert(d.Type==D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE && d.Format==21);
 assert(!AdmissionAllocationPresentStaging(&d) && described==2);
#endif
 return 0;
}
'''

PLACEMENT_CASES = r'''
int main(void) {
  /* The shim's validator takes class, CPU visibility and size; the type and
   * format it leaves come from replay_type/replay_format. */
  for (unsigned pool = 0; pool < 2; ++pool)
  for (unsigned staging = 0; staging < 2; ++staging) {
    ADMISSION_CONTEXT ctx = {1, 0, 0, 0};
    INPUT in = {0, 1, 16384000};
    DXGK_ALLOCATIONINFO info = {0};
    DXGKARG_CREATEALLOCATION args = {1, &info, 0, 0, 0};
    info.pPrivateDriverData = &in; info.PrivateDriverDataSize = sizeof(in);
    replay_pool_present = pool; replay_reserved = 0; replay_reserve_fail = 0;
    replay_staging = staging; replay_events = 0;
    assert(AdmissionCreateAllocationImpl(&ctx, &args) == STATUS_SUCCESS);
    if (!staging) {
      /* CDD shadow and GDI staging: the aperture only, as before */
      assert(info.PreferredSegment.SegmentId0 == 1u);
      assert(info.SupportedReadSegmentSet == 1u && info.SupportedWriteSegmentSet == 1u);
      assert(info.FlagsWddm2.AccessedPhysically && !replay_reserved && !replay_events);
    } else {
      assert(info.PreferredSegment.SegmentId0 == (pool ? 3u : 2u));
      assert(info.SupportedReadSegmentSet == (pool ? 5u : 3u));
      assert(info.SupportedWriteSegmentSet == info.SupportedReadSegmentSet);
      assert(!info.FlagsWddm2.AccessedPhysically);
      assert(replay_reserved == (pool ? 16384000u : 0u) && replay_events == 1u);
    }
    assert(info.FlagsWddm2.CpuVisible);
    assert(!((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->NativeLayout);
    free(info.hAllocation);
  }
  /* What dxgkrnl's staging surface never is keeps the old placement, whatever
   * its description says: a runtime resource (it carries resource data), an
   * R105 request. A class BO and an R105 resource are marked as no picture. */
  for (unsigned kind = 0; kind < 3; ++kind) {
    ADMISSION_CONTEXT ctx = {1, 0, 0, 0};
    union { INPUT in; ADMISSION_WIN32_ALLOCATION_CREATE whole; } u = {{kind == 2, 1, 16384000}};
    DXGK_ALLOCATIONINFO info = {0};
    ADMISSION_PRESENT_RESOURCE_DATA data = {0};
    DXGKARG_CREATEALLOCATION args = {1, &info, 0, 0, 0};
    info.pPrivateDriverData = &u; info.PrivateDriverDataSize = sizeof(INPUT);
    if (kind == 0) {
      args.pPrivateDriverData = &data; args.PrivateDriverDataSize = sizeof(data);
    }
    replay_resource_valid = 1; replay_r105 = kind == 1;
    replay_pool_present = 1; replay_reserved = 0; replay_staging = 1; replay_events = 0;
    assert(AdmissionCreateAllocationImpl(&ctx, &args) == STATUS_SUCCESS);
    assert(!replay_events);
    if (kind != 2)
      assert(info.SupportedWriteSegmentSet == 1u && !replay_reserved &&
             info.FlagsWddm2.AccessedPhysically);
    assert(((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->NativeLayout == (kind != 0));
    free(info.hAllocation);
  }
  replay_r105 = 0;
  {
    /* no memory: a clean refusal, no handle, named */
    ADMISSION_CONTEXT ctx = {1, 0, 0, 0};
    INPUT in = {0, 1, 16384000};
    DXGK_ALLOCATIONINFO info = {0};
    DXGKARG_CREATEALLOCATION args = {1, &info, 0, 0, 0};
    info.pPrivateDriverData = &in; info.PrivateDriverDataSize = sizeof(in);
    replay_pool_present = 1; replay_reserve_fail = 1; replay_staging = 1; replay_events = 0;
    assert(AdmissionCreateAllocationImpl(&ctx, &args) == STATUS_NO_MEMORY);
    assert(!info.hAllocation && replay_events == 0x100u);
  }
  return 0;
}
'''

BLT_CASES = r'''
#include <assert.h>
#include <string.h>
#include "render_present.h"
static unsigned char src[64*64*4],dst[64*64*4];
static int rd(void *c,unsigned long long o,void *b,unsigned n){(void)c;memcpy(b,src+o,n);return 1;}
static int wr(void *c,unsigned long long o,void *b,unsigned n){(void)c;memcpy(dst+o,b,n);return 1;}
static ADMISSION_PRESENT_BLT_INPUT in;
static APPLE_AGX_GDI_RECT all;
static void describe(unsigned sf,unsigned df,unsigned dw,unsigned dh){
 memset(&in,0,sizeof(in));
 assert(AdmissionAllocationDescribe(64,48,4,1,sf,0,&in.Command.SourceDescription));
 assert(AdmissionAllocationDescribe(dw,dh,4,ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING,df,1,
        &in.Command.DestinationDescription));
 in.Command.ContextToken=1;
 in.Command.SourceRect=in.Command.DestinationRect=(APPLE_AGX_GDI_RECT){0,0,64,48};
 all=(APPLE_AGX_GDI_RECT){0,0,dw<64?dw:64,dh<48?dh:48};
 in.Rects=&all;in.RectCount=1;
 assert(AdmissionPresentLocationEncode(1,0x10000,&in.Command.SourceLocation));
 assert(AdmissionPresentLocationEncode(2,0x20000,&in.Command.DestinationLocation));
}
int main(void) {
 static unsigned char command[4096],scratch[64*48*4];
 unsigned used,next,sf,df;unsigned long long copied;
 for(sf=20;sf<40;++sf) for(df=20;df<40;++df) {
  const int allowed=(df==21||df==22)&&(sf==21||sf==22||sf==32||sf==33);
  describe(sf,df,64,48);
  for(unsigned i=0;i<sizeof(src);++i) src[i]=(unsigned char)(i%4+1);
  memset(dst,0,sizeof(dst));
  assert((AdmissionPresentFormatPair(sf,df)!=0)==allowed);
  assert(AdmissionPresentBltEncode(&in,command,sizeof(command),&used,&next)==allowed);
  if(!allowed){assert(AdmissionPresentBltRefusal(&in)==ADMISSION_PRESENT_BLT_BAD_FORMAT_PAIR);continue;}
  {
   const int unchanged=sf==21||(sf==22&&df==22);
   const unsigned pair=AdmissionPresentFormatPair(sf,df);
   assert((pair==ADMISSION_PRESENT_PAIR_COPY)==unchanged);
   assert(!!(pair&ADMISSION_PRESENT_PAIR_SWAP)==(sf>=32));
   assert(!!(pair&ADMISSION_PRESENT_PAIR_OPAQUE)==(df==21&&(sf==22||sf==33)));
   /* the CPU copies equal pixels and never passes a wrong colour off as done */
   assert(AdmissionPresentBltExecute(command,used,rd,wr,command,scratch,sizeof(scratch),
                                     &copied)==unchanged);
   if(!unchanged){assert(!dst[0]&&!dst[1]&&!dst[2]&&!dst[3]);continue;}
   assert(copied==64*48*4 && dst[0]==1 && dst[1]==2 && dst[2]==3 && dst[3]==4);
  }
 }
 /* a window smaller than its back buffer: the sub-rects are the clip */
 describe(21,22,40,30);
 memset(dst,0,sizeof(dst));
 assert(AdmissionPresentBltEncode(&in,command,sizeof(command),&used,&next));
 assert(AdmissionPresentBltExecute(command,used,rd,wr,command,scratch,sizeof(scratch),&copied));
 assert(copied==40*30*4 && !dst[40*30*4]);
 all.Right=41;
 assert(!AdmissionPresentBltEncode(&in,command,sizeof(command),&used,&next));
 assert(AdmissionPresentBltRefusal(&in)==ADMISSION_PRESENT_BLT_BAD_SUBRECT);
 describe(21,22,64,48);in.Command.SourceRect.Right=63;
 assert(!AdmissionPresentBltEncode(&in,command,sizeof(command),&used,&next));
 assert(AdmissionPresentBltRefusal(&in)==ADMISSION_PRESENT_BLT_STRETCH);
 describe(21,22,64,48);in.Command.SourceRect.Right=65;in.Command.DestinationRect.Right=65;
 assert(!AdmissionPresentBltEncode(&in,command,sizeof(command),&used,&next));
 assert(AdmissionPresentBltRefusal(&in)==ADMISSION_PRESENT_BLT_BAD_RECT);
 return 0;
}
'''


def check_start_switch(case, field, value):
    """The start-time reader every such switch shares, run for this value."""
    import test_g4_pool_residency_limit as policy
    source = (RENDER / 'src/pool_windows.c').read_text()
    case.assertEqual(source.count(f'Context->{field} = AdmissionStartSwitch(Context, L"{value}");'), 1)
    reader = function(source, 'AdmissionStartSwitch').replace(
        ', PCWSTR Name)', ')').replace('&name, Name)', f'&name, L"{value}")')
    policy.PoolResidencyLimit.check_registry_reader(
        case, 'AdmissionStartSwitch', value, source=reader)


class PresentStagingSurface(unittest.TestCase):
    def test_staging_surface_is_described_with_the_pitch_the_lock_uses(self):
        source = (RENDER / 'src/allocation_windows.c').read_text()
        body = ''.join(function(source, name) for name in (
            'AdmissionFormatBytesPerPixel', 'AdmissionSurfaceTypeSupported',
            'AdmissionGetStandardAllocationDriverDataImpl',
            'AdmissionDdiGetStandardAllocationDriverData'))
        run_c(self, DESCRIBE_SHIM + body + DESCRIBE_CASES, 'render_allocation.c')

    def test_staging_surface_lies_where_the_gpu_maps_it(self):
        run_c(self, SHIM + allocation_body() + PLACEMENT_CASES)

    def test_format_pairs_clip_and_named_refusals(self):
        run_c(self, BLT_CASES, 'render_present.c', 'render_allocation.c')

    def test_off_switch_is_exact_one(self):
        """Only REG_DWORD 1 turns a fix off; an absent or damaged value keeps it."""
        check_start_switch(self, 'PresentStagingOff', 'Wom1PresentStagingOff')
        check_start_switch(self, 'PresentSkipOff', 'Wom1PresentSkipOff')

    def test_flip_presents_never_reach_the_blt_receipt(self):
        """No flip has Flags.Blt, so it takes neither the blt nor its receipt."""
        source = (RENDER / 'src/callbacks.c').read_text()
        present = function(source, 'AdmissionDdiPresent')
        self.assertEqual(present.count('AdmissionPresentBlt('), 1)
        self.assertRegex(present, r'AdmissionPresentBltFlags\(Present->Flags\.Value\)\) \{\n\s+status = AdmissionPresentBlt\(')
        self.assertNotIn('AdmissionNotePresentStaging', source)


if __name__ == '__main__':
    unittest.main()
