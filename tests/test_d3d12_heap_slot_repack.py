"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

C84 review: a shader-visible descriptor whose texture Asahi re-laid is packed
again in place, so draws that may still read the slot must finish first. But an
engine that copies descriptors into a ring every frame copies the stale packed
form each time: without a mark for "written, not walked since" every such draw
submits and waits for the GPU in its middle. The driver's own create, copy and
visit functions run here over a model of recorded draws: a slot that a draw may
still read is never rewritten, and a fresh slot never waits.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'

SHIM = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
using UINT=unsigned; using UINT64=uint64_t; using SIZE_T=size_t; using BYTE=unsigned char; using LONG=int; using HRESULT=int32_t;
#define VOID void
#define APIENTRY
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
#define FAILED(h) ((h)<0)
constexpr HRESULT S_OK=0,E_FAIL=(HRESULT)0x80004005;
union LARGE_INTEGER{int64_t QuadPart;}; static void QueryPerformanceFrequency(LARGE_INTEGER*v){v->QuadPart=1;} static void QueryPerformanceCounter(LARGE_INTEGER*v){v->QuadPart=0;}
static LONG InterlockedIncrement(volatile LONG*p){return ++*p;}
static std::map<std::string,int> receipts; static void AdmissionUmdDiagnostic(const char*s,HRESULT,const UINT*,UINT){++receipts[s];}
enum:UINT{kDescriptorNone=0,kDescriptorCbv=1,kDescriptorUavBuffer=2,kDescriptorSrvBuffer=3,kDescriptorSrvTexture=5,kDescriptorUavTexture=8,kDescriptorUavTypedBuffer=9};
enum{DXBC_SRV_1D,DXBC_SRV_1D_ARRAY,DXBC_SRV_3D,DXBC_SRV_CUBE,DXBC_SRV_CUBE_ARRAY,DXBC_SRV_OTHER};
enum{D3D12DDI_RD_TEXTURE1D=2,D3D12DDI_RD_TEXTURE3D=4,D3D12DDI_RD_TEXTURECUBE=5};
enum D3D12DDI_DESCRIPTOR_HEAP_TYPE{D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,OTHER_HEAP};
constexpr UINT kCbvSrvUavDescriptorBytes=160,kHeapFormOffset=64;
static UINT DescriptorBytes(D3D12DDI_DESCRIPTOR_HEAP_TYPE){return 160;}
static LONG InterlockedOr(volatile LONG*p,LONG v){const LONG was=*p;*p|=v;return was;}
constexpr UINT HEAP_ZERO_MEMORY=8;static int GetProcessHeap(){return 0;} static void*HeapAlloc(int,UINT,SIZE_T n){return calloc(1,n);}
#include "agx_d3d12_heap_blocks.h"
#define ARRAYSIZE(x) (sizeof(x)/sizeof((x)[0]))
struct AgxD3d12Heap{UINT64 layout;BYTE*cpu;BYTE*mirror;UINT64 bytes;AgxD3d12HeapBlocks*blocks=nullptr;};
struct AgxD3d12Descriptor{UINT kind,reserved;AgxD3d12Heap*heap;UINT layers;};
struct AGX_D3D12_BUFFER{AgxD3d12Heap*heap;}; struct AGX_D3D12_OWNER{HRESULT result=S_OK;}; struct AgxD3d12Device{AGX_D3D12_OWNER*owner;};
struct D3D12DDI_HDEVICE{void*pDrvPrivate;}; struct D3D12DDI_CPU_DESCRIPTOR_HANDLE{SIZE_T ptr;};
static AgxD3d12Device*DeviceOf(D3D12DDI_HDEVICE h){return (AgxD3d12Device*)h.pDrvPrivate;} static AGX_D3D12_OWNER*EnsureOwner(AgxD3d12Device*d){return d->owner;}
static bool DirectHeaps(){return false;} static UINT64 DescriptorHeapBytes(const AgxD3d12Heap*h){return h->bytes;}
static AgxD3d12Heap*visible; static AgxD3d12Heap*MirroredHeapAt(AgxD3d12Device*,const void*p){return (BYTE*)p>=visible->cpu&&(BYTE*)p<visible->cpu+visible->bytes?visible:nullptr;}
static void DescriptorsWritten(AgxD3d12Heap*,const void*,UINT){}
static bool UavDescriptorKind(UINT){return false;} static void AgxD3d12NullTextureDescriptor(BYTE*){}
static void PackHeapForm(AGX_D3D12_OWNER*,AgxD3d12Descriptor*);
static UINT64 AgxD3d12OwnerLayoutKey(AGX_D3D12_OWNER*,const AGX_D3D12_BUFFER*b){return b->heap->layout;}
/* recorded or submitted draws that have not finished: the slots they read */
static std::set<UINT> reading; static int waits;
static HRESULT AgxD3d12OwnerSubmitAndWait(AGX_D3D12_OWNER*o){++waits;if(o->result==S_OK)reading.clear();return o->result;}
'''

MAIN = r'''
static void PackHeapForm(AGX_D3D12_OWNER*,AgxD3d12Descriptor*v){
 if((BYTE*)v>=visible->cpu&&(BYTE*)v<visible->cpu+visible->bytes)assert(!reading.count((UINT)(((BYTE*)v-visible->cpu)/160)));
 HeapFormOf(v)->key=v->heap->layout;}
static AGX_D3D12_OWNER owner; static AgxD3d12Device device{&owner};
static BYTE ring[160*8],gpu[160*8],staging[160*8]; static AgxD3d12Heap heap{0,ring,gpu,sizeof(ring)};
static HRESULT draw(UINT first,UINT n){bool drained=false;UINT packs=0;
 for(UINT i=first;i<first+n;++i){auto*v=(AgxD3d12Descriptor*)(ring+160*i);AGX_D3D12_BUFFER b={v->heap};
  const HRESULT hr=VisitHeapSlot(&owner,&heap,v,&b,i,&drained,&packs);if(FAILED(hr))return hr;
  UINT64 seen;memcpy(&seen,gpu+160*i+64+offsetof(AgxD3d12HeapForm,key),8);assert(seen==v->heap->layout);}
 for(UINT i=first;i<first+n;++i)reading.insert(i);return S_OK;}
static void view(BYTE*to,AgxD3d12Heap*texture){auto*v=(AgxD3d12Descriptor*)to;v->kind=kDescriptorSrvTexture;v->heap=texture;PackViewHeapForm({&device},{(SIZE_T)to},3);}
static void copy(UINT slot,UINT from){assert(!reading.count(slot));CopyDescriptorsSimple({&device},1,{(SIZE_T)(ring+160*slot)},{(SIZE_T)(staging+160*from)},D3D12DDI_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);}
int main(){
 visible=&heap;AgxD3d12Heap t{100,nullptr,nullptr,0},u{200,nullptr,nullptr,0};
 view(staging,&t);view(staging+160,&u);
 t.layout=101;                                              /* re-laid once; the application's own descriptor stays stale */
 for(int frame=0;frame<64;++frame){                         /* a ring of 4 frames, each finished before its slots return */
  const UINT slot=(UINT)(frame%4)*2;reading.erase(slot);reading.erase(slot+1);
  copy(slot,0);copy(slot+1,1);assert(draw(slot,2)==S_OK);assert(draw(slot,2)==S_OK);}
 assert(waits==0);
 u.layout=201;assert(draw(6,2)==S_OK&&waits==1);            /* copied, walked, re-laid, walked: the first draw may still read */
 assert(draw(6,2)==S_OK&&waits==1);
 t.layout=102;u.layout=202;reading.insert(6);assert(draw(6,2)==S_OK&&waits==2);  /* two slots of one walk: one wait */
 reading.clear();copy(0,1);assert(draw(0,1)==S_OK&&waits==2);u.layout=203;assert(draw(0,1)==S_OK&&waits==3);
 view(ring+160*3,&t);t.layout=103;assert(draw(3,1)==S_OK&&waits==3);              /* created in place: fresh as well */
 t.layout=104;owner.result=E_FAIL;assert(draw(3,1)==E_FAIL&&waits==4);
 assert(receipts["measure-d3d12-heap-repack-wait"]==3);     /* the 1st, the 2nd and the failed 4th */
}
'''


def functions(text):
    out = [re.search(r'struct AgxD3d12HeapForm \{.*?\n\};\n', text, re.S).group(0)]
    for head in ('static AgxD3d12HeapForm *HeapFormOf(', 'static bool NullHeapForm(', 'static void MirrorHeapForms(', 'static void PackViewHeapForm(',
                 'static VOID APIENTRY CopyDescriptorsSimple(', 'static HRESULT VisitHeapSlot('):
        found = re.search(r'^' + re.escape(head) + r'[^;{]*\{.*?\n\}\n', text, re.S | re.M)
        out.append(found.group(0))
    return ''.join(out)


class HeapSlotRepack(unittest.TestCase):
    def test_only_a_slot_a_draw_may_read_waits(self):
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 't.cpp', Path(d) / 't'
            src.write_text(SHIM + functions(DDI.read_text()) + MAIN)
            p = subprocess.run(['c++', '-std=c++17', '-g', '-fsanitize=address,undefined', '-I', str(DDI.parent), str(src), '-o', str(exe)],
                               capture_output=True, text=True)
            self.assertEqual(p.returncode, 0, p.stderr[-4000:])
            p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(p.returncode, 0, p.stderr[-4000:])

    def test_both_walks_visit_every_slot_through_it(self):
        text = DDI.read_text()
        self.assertEqual(text.count('VisitHeapSlot('), 3)
        for head in ('static HRESULT UpdateReach(', 'static HRESULT SetStageHeapWalk('):
            start = text.rindex(head)
            walk = text[start:text.index('\n}\n', start)]
            self.assertEqual(walk.count('VisitHeapSlot('), 1, head)
            self.assertNotIn('PackHeapForm(', walk, head)


if __name__ == '__main__':
    unittest.main()
