"""EXP3292: a window with a DISCARD swap chain lost its device on Alt+Enter.

DXGI rotates the application's full-screen buffer (shared primary, released
only through its KM resource) with the new window buffer (released by its
allocation handle).  The driver moved the allocation handle between the two
release records but not how that allocation is released, so the full-screen
allocation went to pfnDeallocateCb in a HandleList and the kernel refused it.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?  Every allocation is freed
exactly once, by the way it was created, never while another live resource
shows it and never through a dead hRTResource, for every mix of buffer
classes, every number of rotations and every destroy order.  The driver code
is the shipped one; the runtime model is what d3d11.dll does: rotation
exchanges the KM resource behind two hRTResource before the driver is called,
and pfnDeallocateCb(hRTResource) releases that KM resource.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

import umd_slot_mock  # umd_slot_array.h is on the include path

from test_r148_shared_retirement import function

ROOT = Path(__file__).resolve().parents[1]
UMD = ROOT / 'drivers/apple-agx/render-admission/umd'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d10_windows.cpp'

BODY = r'''
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using BOOL=int;using VOID=void;using ULONG=unsigned;using UINT=unsigned;using LONG=int;using HRESULT=int32_t;using HANDLE=void*;
using SRWLOCK=int;using ULONG_PTR=uintptr_t;using ULONGLONG=unsigned long long;using D3DKMT_HANDLE=unsigned;
#define APIENTRY
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005u)
#define E_INVALIDARG ((HRESULT)0x80070057u)
#define E_NOTIMPL ((HRESULT)0x80004001u)
#define ERROR_BUSY 170
#define HRESULT_FROM_WIN32(x) ((HRESULT)0x800700aau)
#define HEAP_ZERO_MEMORY 1
#define FAILED(x) ((x)<0)
#define SUCCEEDED(x) ((x)>=0)
#define ZeroMemory(p,n) memset(p,0,n)
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define APPLE_AGX_GPUVA_WINSYS 1
static void InitializeSRWLock(SRWLOCK*p){*p=0;}
static void AcquireSRWLockExclusive(SRWLOCK*){}
static void ReleaseSRWLockExclusive(SRWLOCK*){}
[[maybe_unused]] static LONG InterlockedIncrement(volatile LONG*p){return *p=*p+1;}
static void* GetProcessHeap(){return nullptr;}
static void* HeapAlloc(void*,unsigned,size_t n){return calloc(1,n);}
static void HeapFree(void*,unsigned,void*p){free(p);}
static unsigned rotation_rows,mixed_rows;static UINT last_row[32];
static UINT last_notes;static HRESULT last_status;
void AdmissionUmdDiagnostic(const char*n,HRESULT s,const UINT*v,UINT c){
 if(!strcmp(n,"measure-rotate-identities")){++rotation_rows;mixed_rows+=v[1]&1u;last_notes=v[1];last_status=s;memcpy(last_row,v,c*4);}}
@@HEADER@@
@@LIFETIME@@
@@RETENTION@@
#define ADMISSION_UMD_RESOURCE_MAGIC 0x1234u
struct ADMISSION_UMD_DIRECT_FLIP_RESOURCE {unsigned Of;};
struct D3D10DDI_HRTRESOURCE {HANDLE handle;};
@@RESOURCE@@
struct D3DDDICB_DEALLOCATE {HANDLE hResource;UINT NumAllocations;const D3DKMT_HANDLE*HandleList;};
struct CALLBACKS {HRESULT(*pfnDeallocateCb)(HANDLE,const D3DDDICB_DEALLOCATE*);};
struct ADMISSION_UMD_SCREEN_BUFFER {BOOL Active,Borrowed,Transition,Direct;UINT SubmissionHolds,SourceHolds;unsigned long long Token;D3DKMT_HANDLE KernelAllocation,StagingAllocation;};
enum { AgxUmdKernelDeallocate, AgxUmdKernelUnlock };
static void AdmissionUmdKernelEnter(unsigned site) { (void)site; }
static void AdmissionUmdKernelLeave(void) {}
#include "umd_slot_array.h"
struct ADMISSION_UMD_DEVICE {ADMISSION_UMD_RETIREMENT_QUEUE Retirement;ADMISSION_UMD_PRIMARY_RETENTION PrimaryRetention;CALLBACKS*KernelCallbacks;struct{HANDLE handle;}RuntimeDevice;SRWLOCK ScreenBufferLock;ADMISSION_UMD_SLOT_ARRAY<ADMISSION_UMD_SCREEN_BUFFER,4> ScreenBuffers;};
#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) 4u
struct D3D10DDI_HDEVICE {void*pDrvPrivate;}; struct D3D10DDI_HRESOURCE {void*pDrvPrivate;};
static ADMISSION_UMD_DEVICE*AdmissionUmdDeviceFromHandle(D3D10DDI_HDEVICE x){return (ADMISSION_UMD_DEVICE*)x.pDrvPrivate;}
static ADMISSION_UMD_RESOURCE*AdmissionUmdResourceFromHandle(D3D10DDI_HRESOURCE x){return (ADMISSION_UMD_RESOURCE*)x.pDrvPrivate;}
static unsigned set_errors;
static void AdmissionUmdSetError(ADMISSION_UMD_DEVICE*,HRESULT){++set_errors;}
static void AdmissionUmdRetentionReceipt(const ADMISSION_UMD_DEVICE*,UINT,UINT,HRESULT){}
static void AdmissionUmdScreenForgetAllocation(ADMISSION_UMD_DEVICE*,D3DKMT_HANDLE){}
static void report(void*,HRESULT){++set_errors;}
enum pipe_format{PIPE_FORMAT_NONE,PIPE_FORMAT_BGRA};struct pipe_resource{unsigned Of;};
struct AGX_WIN32_SCREEN_BUFFER{struct{unsigned long long Token;}Transport;};
enum{AgxD3d10DeviceReady=4};
struct AGX_D3D10_WINDOWS_DEVICE{int Stage;ADMISSION_UMD_DEVICE Runtime;};
struct AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE{AGX_D3D10_WINDOWS_DEVICE*Device;ADMISSION_UMD_RESOURCE Resource;AGX_WIN32_SCREEN_BUFFER RenderBuffer;pipe_resource*RenderResource,*Private;};
static HRESULT flush_result=S_OK;
static HRESULT AgxD3d10WindowsFlushRetire(AGX_D3D10_WINDOWS_DEVICE*){return flush_result;}
static BOOL presentation_pipe_format(const pipe_resource*r,pipe_format*f){*f=PIPE_FORMAT_BGRA;return r!=nullptr;}
@@DEALLOCATE@@
@@NEEDS@@
@@RELEASE@@
@@DESTROY@@
@@RECEIPT@@
@@ROTATE@@

/* What goes wrong in every rotation.  The runtime then removes the device but
 * keeps its own exchange, and the application destroys the same resources. */
enum Trouble {None,FlushFails,SlotHeld,SlotLost,Troubles};
/* The kernel and the runtime. */
enum Class {Window,FullShared,FullDevice,Opened,Classes};
struct RtResource {bool Alive;int Km;};              /* what hRTResource names */
struct Allocation {Class Kind;int Km;int Frees;int ShownBy;};
static RtResource rt[4];static Allocation al[4];static unsigned n;
static const char*fault;
static std::map<std::string,unsigned> faults;          /* reason -> times */
static void fail(const char*w){fault=w;++faults[w];}
static void free_allocation(int a){
 if(al[a].Frees++) fail("freed twice");
}
static int destroying=-1;
static HRESULT deallocate(HANDLE,const D3DDDICB_DEALLOCATE*d){
 int a=-1;
 if(d->hResource){
  RtResource*r=(RtResource*)d->hResource;
  if(!r->Alive){fail("dead hRTResource");return E_INVALIDARG;}
  if(r->Km<0){fail("hRTResource without a KM resource");return E_INVALIDARG;}
  a=r->Km;r->Km=-1;
 }else{
  a=(int)(d->HandleList[0]-0x40u);
  /* EXP3292: the handle of a shared KM resource's allocation is refused */
  if(al[a].Kind==FullShared||al[a].Kind==Opened){fail("HandleList names a shared resource's allocation");return E_INVALIDARG;}
 }
 if(al[a].ShownBy>=0 && al[a].ShownBy!=destroying) fail("freed while another resource shows it");
 free_allocation(a);return S_OK;
}
static void run(const std::vector<int>&kinds,unsigned rotations,const std::vector<int>&order,int mode,bool flushEach,Trouble trouble=None){
 n=(unsigned)kinds.size();fault=nullptr;set_errors=0;
 CALLBACKS cb={deallocate};AGX_D3D10_WINDOWS_DEVICE d={};d.Stage=AgxD3d10DeviceReady;d.Runtime.KernelCallbacks=&cb;
 AdmissionUmdRetirementInitialize(&d.Runtime.Retirement,&d.Runtime,AdmissionUmdDeallocateResource,report);
 AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE r[4]={},*list[4];pipe_resource target[4],own[4];
 for(unsigned i=0;i<n;++i){
  const Class k=(Class)kinds[i];
  rt[i]={true,k==FullDevice?-1:(int)i};al[i]={k,rt[i].Km,0,(int)i};
  target[i].Of=own[i].Of=i;list[i]=&r[i];r[i].Device=&d;
  r[i].RenderResource=&target[i];r[i].Private=&own[i];r[i].RenderBuffer.Transport.Token=i+1;
  ADMISSION_UMD_RESOURCE&u=r[i].Resource;u.Magic=ADMISSION_UMD_RESOURCE_MAGIC;u.KernelAllocation=0x40u+i;
  u.RuntimeResource.handle=&rt[i];u.DirectFlip.Of=i;u.WrittenPrimary=k!=Window;u.DxgiFormat=100+i;
  ADMISSION_UMD_RETIREMENT*t=u.Retirement=AdmissionUmdRetirementCreate();
  t->RuntimeResource=&rt[i];t->KernelAllocation=0x40u+i;t->Origin=k==Opened?2u:1u;
  t->Primary=k==FullShared||k==FullDevice;t->Shared=k==FullShared||k==Opened;
  t->DeviceAssociated=k==FullDevice;t->KernelResource=k==Opened?0x90u+i:0u;
  ADMISSION_UMD_SCREEN_BUFFER&s=d.Runtime.ScreenBuffers[i];
  s.Active=s.Borrowed=s.Direct=1;s.Token=i+1;s.KernelAllocation=0x40u+i;
 }
 if(mode>=0) (void)AdmissionUmdRetentionSetDisplayMode(&d.Runtime.PrimaryRetention,0x40u+(unsigned)mode,1);
 for(unsigned q=0;q<rotations;++q){
  /* d3d11.dll: neighbours exchange the KM resource, then the driver. */
  for(unsigned i=0;i+1<n;++i) std::swap(rt[i].Km,rt[i+1].Km);
  flush_result=trouble==FlushFails?E_FAIL:S_OK;
  d.Runtime.ScreenBuffers[0].SubmissionHolds=d.Runtime.ScreenBuffers[0].SourceHolds=d.Runtime.ScreenBuffers[0].Transition=trouble==SlotHeld;
  d.Runtime.ScreenBuffers[0].Active=trouble!=SlotLost;
  BOOL moved=FALSE;const HRESULT hr=AgxD3d10WindowsPresentationRotate(&d,list,n,&moved);
  if(!moved) fail("the runtime's exchange was not followed");
  if(hr!=(trouble==FlushFails?E_FAIL:trouble==SlotLost?E_INVALIDARG:S_OK)) fail("wrong answer to the runtime");
 }
 for(unsigned i=0;i<n;++i){
  const unsigned a=(i+rotations)%n;const ADMISSION_UMD_RESOURCE&u=r[i].Resource;al[a].ShownBy=(int)i;
  if(u.KernelAllocation!=0x40u+a||u.DirectFlip.Of!=a||u.WrittenPrimary!=(al[a].Kind!=Window)||
     r[i].RenderResource->Of!=a||r[i].Private->Of!=a||r[i].RenderBuffer.Transport.Token!=a+1) fail("identity not rotated as a whole");
  if(u.RuntimeResource.handle!=&rt[i]||u.Retirement->RuntimeResource!=&rt[i]||u.DxgiFormat!=100+i) fail("runtime handle rotated");
 }
 D3D10DDI_HDEVICE dh={&d.Runtime};
 for(int i:order){
  D3D10DDI_HRESOURCE rh={&r[i].Resource};destroying=i;
  if(FAILED(AdmissionUmdReleaseRuntimeResource(dh,rh))) fail("release failed");
  AdmissionUmdDestroyResource(dh,rh);
  al[(i+rotations)%n].ShownBy=-1;rt[i].Alive=false;destroying=-1;
  if(flushEach&&!AdmissionUmdRetirementDrain(&d.Runtime.Retirement)) fail("Flush failed: the application loses its device");
 }
 if(!AdmissionUmdRetirementDrain(&d.Runtime.Retirement)) fail("Flush failed: the application loses its device");
 /* The displayed device-associated primary, whoever showed it, outlives its
  * resource; device destroy releases it. */
 const bool kept=mode>=0&&al[mode].Kind==FullDevice;
 if(mode>=0&&al[mode].Frees!=(kept?0:1)) fail(kept?"displayed primary released early":"allocation not freed");
 for(ADMISSION_UMD_RETIREMENT*k;(k=(ADMISSION_UMD_RETIREMENT*)AdmissionUmdRetentionDeviceDestroy(&d.Runtime.PrimaryRetention))!=nullptr;){
  if(FAILED(AdmissionUmdRetirementDeallocate(&d.Runtime.Retirement,k))) fail("retained release failed");
  AdmissionUmdRetirementFree(k);}
 for(unsigned i=0;i<n;++i) if(al[i].Frees!=1) fail("allocation not freed exactly once");
 if(set_errors) fail("error reported to the runtime");
 ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT rest;AdmissionUmdRetirementFinalize(&d.Runtime.Retirement,&rest);
}
int main(){
 unsigned cases=0,bad=0;
 { /* a resource without a release record: nothing can follow, and the reason is written */
  AGX_D3D10_WINDOWS_DEVICE d={};d.Stage=AgxD3d10DeviceReady;AGX_D3D10_WINDOWS_PRESENTATION_RESOURCE a={},*list[2]={&a,nullptr};BOOL moved=TRUE;
  if(AgxD3d10WindowsPresentationRotate(&d,list,2,&moved)!=E_INVALIDARG||moved){printf("unknown resource accepted\n");return 1;}
  if(last_notes!=0x200u||last_status!=E_INVALIDARG){printf("no reason in the receipt\n");return 1;}
 }
 for(unsigned count=2;count<=3;++count){
  unsigned total=1;for(unsigned i=0;i<count;++i) total*=Classes;
  for(unsigned code=0;code<total;++code){
   std::vector<int> kinds;for(unsigned i=0,c=code;i<count;++i,c/=Classes) kinds.push_back((int)(c%Classes));
   for(unsigned rotations=0;rotations<=count+1;++rotations) for(int mode=-1;mode<(int)count;++mode) for(int each=0;each<2;++each){
    std::vector<int> order;for(unsigned i=0;i<count;++i) order.push_back((int)i);
    do{ run(kinds,rotations,order,mode,each!=0);++cases;
     if(fault) ++bad;
    }while(std::next_permutation(order.begin(),order.end()));
   }}}
 if(bad){printf("%u of %u cases fail\n",bad,cases);for(auto&f:faults) printf("%6u %s\n",f.second,f.first.c_str());return 1;}
 /* the receipt: bounded, and it names what each resource shows afterwards */
 if(rotation_rows!=72||mixed_rows!=63){printf("receipt rows %u mixed %u\n",rotation_rows,mixed_rows);return 1;}
 for(int t=1;t<Troubles;++t) for(unsigned code=0;code<Classes*Classes*Classes;++code) for(unsigned rotations=1;rotations<=3;++rotations){
  std::vector<int> order={0,1,2};
  do{ run({(int)(code%Classes),(int)(code/Classes%Classes),(int)(code/Classes/Classes)},rotations,order,-1,true,(Trouble)t);++cases;
   if(fault){printf("trouble %d: %s\n",t,fault);return 1;}
  }while(std::next_permutation(order.begin(),order.end()));
 }
 printf("rotation release: PASS %u cases\n",cases);
}
'''


def optional(text, name):
    found = re.search(r'static inline \w+ ' + name + r'\(', text)
    return 'static inline ' + function(text.replace('static inline ', ''), name) if found else ''


class RotationRelease(unittest.TestCase):
    def test_every_allocation_is_freed_once_the_way_it_was_created(self):
        umd = (UMD / 'src/umd.c').read_text()
        internal = (UMD / 'src/umd_internal.h').read_text()
        winsys = WINSYS.read_text()
        resource = re.search(r'typedef struct _ADMISSION_UMD_RESOURCE \{.*?\} ADMISSION_UMD_RESOURCE;',
                             internal, re.S).group(0)
        receipt = re.search(r'enum \{\n  ROTATE_FLUSH.*?\nstatic void rotation_receipt\(.*?\n\}\n', winsys, re.S)
        parts = {
            'HEADER': (UMD / 'include/umd_resource_lifetime.h').read_text().replace('#include <windows.h>', ''),
            'LIFETIME': '\n'.join(x for x in (UMD / 'src/umd_resource_lifetime.c').read_text().splitlines()
                                  if not x.startswith('#include')),
            'RETENTION': (UMD / 'include/umd_primary_retention.h').read_text(),
            'RESOURCE': resource + '\n' + optional(internal, 'AdmissionUmdResourceExchangeIdentity'),
            'DEALLOCATE': function((UMD / 'src/umd_runtime_device.c').read_text(), 'AdmissionUmdDeallocateResource'),
            'NEEDS': function(umd, 'AdmissionUmdRetirementNeedsRuntimeResource'),
            'RELEASE': function(umd, 'AdmissionUmdReleaseRuntimeResource'),
            'DESTROY': function(umd, 'AdmissionUmdDestroyResource'),
            'RECEIPT': receipt.group(0) if receipt else '',
            'ROTATE': function(winsys, 'AgxD3d10WindowsPresentationRotate'),
        }
        body = BODY
        for tag, value in parts.items():
            body = body.replace('@@' + tag + '@@', value)
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / 'replay.cpp', Path(tmp) / 'replay'
            source.write_text(body)
            built = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                    '-fsanitize=address,undefined', str(source), '-o', str(binary)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(binary)], text=True, capture_output=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn('rotation release: PASS', ran.stdout)


if __name__ == '__main__':
    unittest.main()
