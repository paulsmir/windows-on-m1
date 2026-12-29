"""The GDI bounce arena: its memory, its mapping and its copies.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a row copied to a wrong place when the surface's 4 KiB pages lie scattered,
  or bytes beside the touched rows changed; a row lost where a window ends in it;
- a copy through a missing, read-only or not system page, or through tables
  Windows does not believe in any more (it may have given the pages away);
- the graph lock held for the whole copy, or a mapping kept across a gap, or
  left behind; a copy without an end;
- cache maintenance missing, or on the wrong side of the copy;
- a leaf left behind that points at pages which go back to Windows, when the
  mapping of the arena fails at any page;
- memory leaked or freed twice when any allocation fails; more arenas than the
  cap; a second try in the path of a job.
Runs the production bodies.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from g3_vidmm_replay import body
from test_gdi_cpu_draw import FIXTURE as DRAW

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"
SHARED = ROOT / "drivers/apple-agx/shared"


def static(source, name):
    return re.search(r"^static [^;{}]*?\b" + name + r"\([^;{}]*\) \{.*?^}",
                     source, re.S | re.M).group(0)


COPY = r'''
#define VOID void
#define PAGE_SIZE 0x1000u
#define PAGE_SHIFT 12
#define ADMISSION_POOL_TAG 7u
#define MDL_PAGES_LOCKED 2
#define KernelMode 0
#define RtlCopyMemory memcpy
typedef ULONGLONG PFN_NUMBER;
typedef struct {int MdlFlags;SIZE_T Bytes;PFN_NUMBER Frames[64];} MDL;
static PFN_NUMBER *MmGetMdlPfnArray(MDL *m){return m->Frames;}
static void MmInitializeMdl(MDL *m,void *base,SIZE_T n){assert(!base);m->MdlFlags=0;m->Bytes=n;}
typedef struct {MDL *Pages;PUCHAR Cpu;MDL *Part;MDL *View;PVOID Window;} ADMISSION_GDI_BOUNCE_MEMORY;
static unsigned char shown[ADMISSION_GDI_BOUNCE_WINDOW_BYTES] __attribute__((aligned(4096)));
static MDL *mapped; static int views,refuse_view;
static void *MmMapLockedPagesWithReservedMapping(void *w,ULONG tag,MDL *m,int cache){
 assert(w==shown&&tag==ADMISSION_POOL_TAG&&cache==MmCached&&!mapped&&(m->MdlFlags&MDL_PAGES_LOCKED)&&m->Bytes&&m->Bytes<=sizeof(shown)&&*lock);
 if(refuse_view&&!--refuse_view)return NULL;
 for(SIZE_T i=0;i<m->Bytes/4096;++i){const ULONGLONG o=(m->Frames[i]<<12)-SYSTEM;assert(o+4096<=sizeof(sys));memcpy(shown+i*4096,sys+o,4096);}
 mapped=m;++views;return shown;}
static void MmUnmapReservedMapping(void *w,ULONG tag,MDL *m){assert(w==shown&&tag==ADMISSION_POOL_TAG&&m==mapped);
 for(SIZE_T i=0;i<m->Bytes/4096;++i)memcpy(sys+((m->Frames[i]<<12)-SYSTEM),shown+i*4096,4096);
 memset(shown,0xdd,sizeof(shown));mapped=NULL;}
static MDL whole,part; static int reuse,flushes,flushed_read; static ULONG flushed; static int views_at_flush;
static void MmPrepareMdlForReuse(MDL *m){assert(m==&part);reuse=1;}
static void *MmGetMdlVirtualAddress(MDL *m){return m;}
static void IoBuildPartialMdl(MDL *s,MDL *t,void *va,ULONG n){assert(s==&whole&&t==&part&&va==s&&reuse&&n);reuse=0;t->Bytes=n;}
static void KeFlushIoBuffers(MDL *m,BOOLEAN read,BOOLEAN dma){assert(m==&part&&dma);++flushes;flushed_read=read;flushed=(ULONG)m->Bytes;views_at_flush=views;}
'''

COPY_MAIN = r'''
static unsigned char arena[APPLE_AGX_GDI_BOUNCE_BYTES],old[sizeof(sys)],oldarena[sizeof(arena)];
static ADMISSION_GDI_BOUNCE_MEMORY memory={&whole,arena,&part,&whole,shown};
static MDL view;static const APPLE_AGX_GDI_JOB none; /* whole segments only */
/* 24 scattered pages, all of `sys` but the last 8 */
#define FRAME(i) (((i)*7u+3u)%24u)
#define AT(o) (sys+FRAME((unsigned)((o)>>12))*4096u+((o)&4095u))
static void lay(void){for(unsigned i=0;i<24;++i)map(DST+i*4096ULL,i%3?APERTURE+FRAME(i)*4096ULL:SYSTEM+FRAME(i)*4096ULL,i%3?1:0,APPLE_AGX_GPUVA_G3_VALID|APPLE_AGX_GPUVA_G3_WRITE);}
static void fill(void){for(unsigned i=0;i<sizeof(sys);++i)sys[i]=(unsigned char)(i*31u+(i>>8));for(unsigned i=0;i<0x40000;++i)arena[i]=(unsigned char)(i*17u+(i>>9)+5u);
 memcpy(old,sys,sizeof(sys));memcpy(oldarena,arena,sizeof(arena));}
static void poison(void){if(gaps==1){process.Poisoned=1;memcpy(old,sys,sizeof(sys));}}
static void move(void){if(gaps==1){/* the last page moves to frame 30; its old frame has a new owner */
 memcpy(sys+30*4096,AT(23*4096u),4096);memset(AT(23*4096u),0x77,4096);map(DST+23*4096ULL,SYSTEM+30*4096ULL,0,APPLE_AGX_GPUVA_G3_VALID|APPLE_AGX_GPUVA_G3_WRITE);}}
static ADMISSION_CONTEXT adapter;static ADMISSION_G3_STATE state;static ADMISSION_RENDER_CONTEXT context;
static BOOLEAN copy(const APPLE_AGX_GDI_BOUNCE *p,BOOLEAN out){BOOLEAN r;state.Lock=1;lock=&state.Lock;taken=now;gaps=0;held=0;r=AdmissionG3GdiBounceCopyLocked(&state,&context,out?NULL:&none,p,out);assert(state.Lock==1&&!mapped);if(now-taken>held)held=now-taken;state.Lock=0;return r;}
int main(void){
 APPLE_AGX_GPUVA_G3_NODE middle={0},root={0};ADMISSION_G3_TABLE_SHADOW shadow={NULL,3,ptes};
 static const struct{ULONG start,pitch,bytes,rows;}shape[]={
  {0,4096,4096,24},{0x123,1000,1000,70},{0x456,1000,3,90},{0xffe,5000,4,18},{0x10,9000,8000,10},{0x17000,64,64,64},{0x800,0x1000,0x900,23},{5,24*4096-5,24*4096-5,1}};
 adapter.GpuvaG3State=&state;state.Adapter=&adapter;memory.View=&view;
 middle.Ipa=2;middle.AuxIpa=3;root.Ipa=1;root.AuxIpa=2;root.Next=&middle;
 process.State=&state;process.Graph.Created=1;process.Graph.RootIpa=1;process.Graph.Parents=&root;process.TableShadows=&shadow;
 process.BounceMemory=&memory;process.BounceMapped=1;context.GpuvaG3Process=&process;context.GpuvaG3RootIpa=1;
 for(int out=0;out<2;++out)for(unsigned n=0;n<sizeof(shape)/sizeof(shape[0]);++n){
  const LONG *c=(const LONG*)&adapter.GdiBounce[out?AdmissionGdiBounceRowsOut:AdmissionGdiBounceRowsIn];const LONG rows=c[0];
  APPLE_AGX_GDI_BOUNCE p={0};APPLE_AGX_GDI_BOUNCE_SEGMENT *s=&p.Segments[1];
  p.Count=3;p.Out=1;p.Bytes=0x40000;p.Segments[0]=(APPLE_AGX_GDI_BOUNCE_SEGMENT){0xdead0000ULL,4096,4096,1,0,(unsigned)out,(unsigned)!out};/* the other way: not touched */
  s->Va=DST+shape[n].start;s->Pitch=shape[n].pitch;s->RowBytes=shape[n].bytes;s->Rows=shape[n].rows;s->Offset=0x1000u+shape[n].start%16u;s->In=!out;s->Out=out;
  p.Segments[2]=*s;p.Segments[2].Rows=1;p.Segments[2].Offset=0x38000;p.Segments[2].In=!out;p.Segments[2].Out=0;
  lay();fill();flushes=0;views=0;assert(copy(&p,out));
  for(ULONG y=0;y<s->Rows;++y)for(ULONG x=0;x<s->RowBytes;++x){const ULONG o=y*s->Pitch+x;unsigned char*const a=oldarena+s->Offset+o;
   if(out)old[AT(shape[n].start+o)-sys]=*a;else *a=old[AT(shape[n].start+o)-sys];}
  if(!out)for(ULONG x=0;x<s->RowBytes;++x)oldarena[0x38000+x]=old[AT(shape[n].start+x)-sys];
  assert(!memcmp(old,sys,sizeof(sys))&&!memcmp(oldarena,arena,sizeof(arena)));
  /* the arena leaves the cache after the copy in, and enters it before the copy out */
  assert(flushes==1&&flushed==p.Bytes&&flushed_read==out&&views_at_flush==(out?0:views)&&(WINDOWS>1||views<=3));
  assert(c[0]==rows+(LONG)s->Rows+!out);
 }
 {APPLE_AGX_GDI_BOUNCE p={0};APPLE_AGX_GDI_BOUNCE_SEGMENT *s=p.Segments;ULONG n;
  p.Count=1;p.Bytes=24*4096;p.Out=1;*s=(APPLE_AGX_GDI_BOUNCE_SEGMENT){DST,4096,4096,24,0,1,1};
  /* any page missing, read-only, or not in system memory: no copy through it */
  for(int out=0;out<2;++out)for(n=0;n<24;++n)for(int k=0;k<4;++k){lay();fill();
   if(k==0)map(DST+n*4096ULL,0,0,0);
   if(k==1)map(DST+n*4096ULL,SYSTEM+FRAME(n)*4096ULL,0,APPLE_AGX_GPUVA_G3_VALID);
   if(k==2)map(DST+n*4096ULL,LOCAL+0x5000,2,APPLE_AGX_GPUVA_G3_VALID|APPLE_AGX_GPUVA_G3_WRITE);
   if(k==3)refuse_view=1;
   flushes=0;const BOOLEAN r=copy(&p,out);assert(r==(k==1&&!out));if(!r&&!out)assert(!flushes);
   if(!r&&(WINDOWS==1||!out))assert(!memcmp(old,sys,sizeof(sys)));}
  /* gaps: with two segments of one window each, or of four */
  p.Count=2;s[0].Rows=12;s[1]=s[0];s[1].Va+=12*4096;s[1].Offset=12*4096;
  lay();fill();meanwhile=move;tick=ADMISSION_GDI_CPU_SLICE_US;assert(copy(&p,FALSE));assert(gaps>=1&&held<=4u*ADMISSION_GDI_CPU_SLICE_US);
  for(n=0;n<24*4096u;++n)assert(arena[n]==old[AT(n)-sys]);
  /* refused in a gap: not one byte more, in either direction */
  for(int out=0;out<2;++out){lay();fill();meanwhile=poison;flushes=0;assert(!copy(&p,out)&&gaps==1&&!memcmp(old,sys,sizeof(sys))&&flushes==out);process.Poisoned=0;}
  meanwhile=NULL;
  /* an end */
  lay();fill();tick=ADMISSION_GDI_CPU_LIMIT_MS*1000u;assert(!copy(&p,FALSE)&&gaps==1);tick=0;
  /* tables that are not Windows', or no arena: nothing is touched */
  for(n=0;n<5;++n){lay();fill();process.Poisoned=n==0;process.Graph.Uncertain=n==1;context.GpuvaG3Closing=n==2;process.BounceMapped=n!=3;process.BounceMemory=n==4?NULL:&memory;
   views=flushes=0;assert(!copy(&p,TRUE)&&!views&&!flushes&&!memcmp(old,sys,sizeof(sys)));}
 }
 puts("gdi bounce copy: PASS");return 0;}
'''

ARENA = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "render_gdi_job.h"
#include "apple_agx_g3_tvb.h"
#include "apple_agx_g3_private_pool.h"
typedef unsigned UINT,ULONG;typedef int LONG,NTSTATUS,BOOLEAN;typedef unsigned long long ULONGLONG,PFN_NUMBER;typedef long long LONGLONG;typedef size_t SIZE_T;typedef unsigned char*PUCHAR;typedef void*PVOID;
typedef union{LONGLONG QuadPart;}PHYSICAL_ADDRESS;
#define VOID void
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(x) ((x)>=0)
#define PAGE_SIZE 0x1000u
#define PAGE_SHIFT 12
#define ADMISSION_POOL_TAG 7u
#define ADMISSION_HVC_PHYSICAL_LIMIT 0x1000000000ULL
#define POOL_FLAG_NON_PAGED 64
#define MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS 1
#define MM_ALLOCATE_FULLY_REQUIRED 2
enum{MmCached=1,KernelMode=0,NormalPagePriority=16,MdlMappingNoExecute=0x40000000,AppleAgxGpuvaG3PrivateBacking=9};
#define RtlZeroMemory(p,n) memset(p,0,n)
#define KeMemoryBarrier() ((void)0)
#define InterlockedIncrement(p) (++*(p))
#define InterlockedDecrement(p) (--*(p))
#define InterlockedExchange(p,v) (*(p)=(v))
#define AGX_GPUVA_V5_RUN_PAGES 32u
#define PAGES (APPLE_AGX_GDI_BOUNCE_BYTES/4096u)
#define LEAVES (PAGES/4u)
typedef struct{SIZE_T Bytes;PFN_NUMBER Frames[PAGES];}MDL;
static int live,calls,fail_at,bad_frames,held; /* every allocation can fail */
static int refuse(void){return ++calls==fail_at;}
static void *get(SIZE_T n){assert(!held);if(refuse())return NULL;++live;return malloc(n);}
static void put(void*p){assert(p&&!held);--live;free(p);}
#define ExAllocatePool2(f,n,t) get(n)
#define ExFreePoolWithTag(p,t) put(p)
#define ExFreePool(p) put(p)
static int frames_live;
static MDL*MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS l,PHYSICAL_ADDRESS h,PHYSICAL_ADDRESS s,SIZE_T n,int cache,int flags){MDL*m;
 assert(!l.QuadPart&&(ULONGLONG)h.QuadPart<ADMISSION_HVC_PHYSICAL_LIMIT&&s.QuadPart==0x10000&&n==APPLE_AGX_GDI_BOUNCE_BYTES&&cache==MmCached&&flags==3);
 m=get(sizeof(*m));if(!m)return NULL;++frames_live;m->Bytes=n;for(unsigned i=0;i<PAGES;++i)m->Frames[i]=0x100000u+(PAGES/16u-1u-i/16u)*32u+i%16u;
 if(bad_frames==1)m->Bytes-=4096;if(bad_frames==2)m->Frames[PAGES-1]+=1;if(bad_frames==3)for(unsigned i=0;i<16;++i)m->Frames[i]+=4;return m;}
static void MmFreePagesFromMdl(MDL*m){(void)m;--frames_live;}
#define MmGetMdlByteCount(m) ((m)->Bytes)
#define MmGetMdlPfnArray(m) ((m)->Frames)
#define MmGetMdlVirtualAddress(m) ((void*)(m))
static unsigned char cpu;static int cpu_live;
static void*MmMapLockedPagesSpecifyCache(MDL*m,int mode,int cache,void*b,int bug,int prio){(void)m;assert(!mode&&cache==MmCached&&!b&&!bug&&prio==(NormalPagePriority|MdlMappingNoExecute));if(refuse())return NULL;++cpu_live;return&cpu;}
static void MmUnmapLockedPages(void*p,MDL*m){(void)m;assert(p==&cpu);--cpu_live;}
#define IoAllocateMdl(v,n,a,b,c) ((MDL*)get(8))
#define IoFreeMdl(p) put(p)
#define MmSizeOfMdl(b,n) ((void)(b),(n)/4096u*8u+48u)
#define MmAllocateMappingAddress(n,t) get(8)
#define MmFreeMappingAddress(p,t) put(p)
typedef struct{MDL*Pages;PUCHAR Cpu;MDL*Part;MDL*View;PVOID Window;}ADMISSION_GDI_BOUNCE_MEMORY;
typedef struct{volatile LONG GdiBounce[AdmissionGdiBounceCounters];}ADMISSION_CONTEXT;
typedef struct{void*CpuAddress;ULONGLONG GuestIpaAddress;SIZE_T Bytes;}ADMISSION_BACKEND_MEMORY_VIEW;
typedef struct{ADMISSION_CONTEXT*Adapter;int Lock,PrivatePool;struct{ULONGLONG RunPages;}Client;}ADMISSION_G3_STATE;
typedef struct{int Uncertain,JobInFlight;unsigned long long ProcessId;}GRAPH;
typedef struct{ADMISSION_G3_STATE*State;GRAPH Graph;ULONGLONG BounceVa,BounceLeafIpa,PrivateMiddleIpa;APPLE_AGX_G3_PRIVATE_EXTENT BounceLeafTable;ADMISSION_GDI_BOUNCE_MEMORY*BounceMemory;BOOLEAN BounceMapped,BounceRefused,Poisoned;}ADMISSION_G3_PROCESS;
#define ADMISSION_G3_POISON(p,f) ((p)->Poisoned=TRUE)
#define ExAcquireFastMutex(l) (assert(!held),held=1,(void)(l))
#define ExReleaseFastMutex(l) (assert(held),held=0,(void)(l))
#define AppleAgxG3PrivateAllocate replay_allocate
static unsigned char store[0x10000];static ULONGLONG leaf[LEAVES];static int step,stop_at,uncertain,unmap_fails,extents;
static int broken(GRAPH*g){assert(held);if(++step!=stop_at)return 0;if(uncertain)g->Uncertain=1;return 1;}
static NTSTATUS AdmissionMemoryRuntimePrivateView(ADMISSION_CONTEXT*a,ADMISSION_BACKEND_MEMORY_VIEW*v){(void)a;v->CpuAddress=store;v->GuestIpaAddress=0x5000000;return 0;}
static int AppleAgxG3PrivateAllocate(int*p,unsigned long long o,unsigned n,APPLE_AGX_G3_PRIVATE_EXTENT*e){(void)p;(void)o;assert(held&&n==0x10000);if(++step==stop_at)return 0;e->Offset=0;e->Bytes=n;++extents;memset(store,0xee,n);return 1;}
static int AdmissionG3PrivateFreeExtent(ADMISSION_G3_PROCESS*p,ADMISSION_BACKEND_MEMORY_VIEW*v,APPLE_AGX_G3_PRIVATE_EXTENT*e){(void)p;(void)v;(void)e;--extents;return 1;}
static int AppleAgxGpuvaG3GraphRegisterTable(GRAPH*g,ULONGLONG ipa,unsigned level){assert(ipa==0x5000000&&level==2);for(unsigned i=0;i<sizeof(store);++i)assert(!store[i]);return !broken(g);}
static int AppleAgxGpuvaG3GraphAttachPrivate(GRAPH*g,ULONGLONG va,ULONGLONG middle,ULONGLONG l){assert(va&&middle&&l==0x5000000);return !broken(g);}
static UINT AppleAgxGpuvaG3GraphMapRun(GRAPH*g,ULONGLONG l,UINT first,const unsigned long long*pages,UINT n,int write,int kind,int x,void*y){UINT i;(void)x;(void)y;
 assert(l==0x5000000&&write&&kind==AppleAgxGpuvaG3PrivateBacking&&n<=AGX_GPUVA_V5_RUN_PAGES);for(i=0;i<n;++i){if(broken(g))break;assert(!leaf[first+i]);leaf[first+i]=pages[i];}return i;}
static int AppleAgxGpuvaG3GraphUpdateLeafBacking(GRAPH*g,ULONGLONG l,UINT i,ULONGLONG pa,int w,int kind){assert(l==0x5000000&&w&&kind==AppleAgxGpuvaG3PrivateBacking&&!(pa&0x3fff));if(leaf[i]){assert(leaf[i]==pa);return 1;}if(g->Uncertain||broken(g))return 0;leaf[i]=pa;return 1;}
static int AdmissionG3TvbUnmapPages(ADMISSION_G3_PROCESS*p,ULONGLONG l,UINT first,UINT n){(void)p;assert(held&&l==0x5000000&&!first&&n==LEAVES);if(unmap_fails)return 0;memset(leaf,0,sizeof(leaf));return 1;}
@@FUNCS@@
static ADMISSION_CONTEXT a;static ADMISSION_G3_STATE s;static ADMISSION_G3_PROCESS p;
static int leaves(void){int n=0;for(unsigned i=0;i<LEAVES;++i)n+=leaf[i]!=0;return n;}
static void fresh(int run){assert(!live&&!frames_live&&!cpu_live);memset(&a,0,sizeof(a));memset(&s,0,sizeof(s));memset(&p,0,sizeof(p));memset(leaf,0,sizeof(leaf));s.Adapter=&a;s.Client.RunPages=(ULONGLONG)run;p.State=&s;p.BounceVa=0x1210000000ULL;p.PrivateMiddleIpa=1;calls=step=fail_at=stop_at=bad_frames=extents=uncertain=unmap_fails=0;}
static void end(void){if(p.BounceMemory)AdmissionGdiBounceFree(p.BounceMemory);p.BounceMemory=NULL;assert(!live&&!frames_live&&!cpu_live);}
#define WHY a.GdiBounce[AdmissionGdiBounceArenaWhy]
#define COUNT a.GdiBounce[AdmissionGdiBounceArenas]
int main(void){
 for(int run=0;run<=48;run+=16){
  fresh(run);AdmissionG3GdiBounceEnsure(&p);assert(p.BounceMapped&&COUNT==1&&!WHY&&leaves()==LEAVES);
  for(unsigned i=0;i<LEAVES;++i)assert(leaf[i]==p.BounceMemory->Pages->Frames[i*4]<<12);
  const int c=calls;AdmissionG3GdiBounceEnsure(&p);assert(calls==c&&COUNT==1);end();}
 const int all=6;
 for(int i=1;i<=all;++i){fresh(32);fail_at=i;AdmissionG3GdiBounceEnsure(&p);assert(!p.BounceMemory&&!p.BounceMapped&&!COUNT&&WHY==2&&!leaves());end();}
 for(int i=1;i<=3;++i){fresh(32);bad_frames=i;AdmissionG3GdiBounceEnsure(&p);assert(!p.BounceMemory&&!COUNT&&WHY==2);end();}
 for(int run=0;run<=32;run+=32)for(int mode=0;mode<3;++mode)for(int i=1;i<=(int)LEAVES+3;++i){
  fresh(run);stop_at=i;uncertain=mode==1;unmap_fails=mode==2;AdmissionG3GdiBounceEnsure(&p);
  if(p.BounceMapped){/* a run that stopped is finished page by page */assert(run&&i>3&&!p.Graph.Uncertain&&leaves()==LEAVES);end();continue;}
  assert(p.BounceRefused&&(WHY==3||WHY==4));
  assert(!leaves()||p.Poisoned); /* nothing points at the pages, or nobody runs in this process */
  {const int c=calls,t=step;held=1;assert(!AdmissionG3GdiBounceMapLocked(&p)&&calls==c&&step==t);held=0;}
  if(i==2)assert(extents==(mode==1));
  end();}
 /* the cap */
 fresh(32);COUNT=ADMISSION_GDI_BOUNCE_ARENAS;AdmissionG3GdiBounceEnsure(&p);assert(!p.BounceMemory&&!calls&&COUNT==(LONG)ADMISSION_GDI_BOUNCE_ARENAS&&WHY==1);
 /* no window (the switch is off): nothing */
 fresh(32);p.BounceVa=0;AdmissionG3GdiBounceEnsure(&p);assert(!calls&&!COUNT&&!WHY);
 /* busy at first: mapped later, without a new allocation */
 fresh(32);p.Graph.JobInFlight=1;AdmissionG3GdiBounceEnsure(&p);assert(p.BounceMemory&&!p.BounceMapped&&!p.BounceRefused);p.Graph.JobInFlight=0;
 {const int c=calls;held=1;assert(AdmissionG3GdiBounceMapLocked(&p)&&calls==c);held=0;}end();
 puts("gdi bounce arena: PASS");return 0;}
'''


class GdiBounceCopy(unittest.TestCase):
    def run_c(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "t.c").write_text(code)
            built = subprocess.run(
                [os.environ.get("CC", "clang"), "-O1", "-std=c11", "-Wall", "-Wextra",
                 "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                 "-fsanitize=address,undefined",
                 "-fno-sanitize-recover=all", "-I", str(RENDER / "include"),
                 "-I", str(SHARED / "include"), str(path / "t.c"),
                 str(SHARED / "src/apple_agx_gdi_job.c"),
                 str(SHARED / "src/apple_agx_cdm.c"), "-o", str(path / "t")],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-6000:])
            ran = subprocess.run([str(path / "t")], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr[-4000:])

    def test_copies(self):
        source = (RENDER / "src/gpuva_g3_paging_windows.c").read_text()
        funcs = COPY + "\n".join(
            [body(source, n) for n in ("AdmissionG3FindPagingEdge", "AdmissionG3ResolveLogicalVa",
                                       "AdmissionG3SnapshotAperture")] +
            [static(source, n) for n in ("AdmissionG3GdiTableCurrent", "AdmissionG3GdiBounceMapPages",
                                         "AdmissionG3GdiBounceFlush")] +
            [body(source, "AdmissionG3GdiBounceCopyLocked")])
        shim = DRAW.split("static unsigned char spare", 1)[0]
        for old, new in (
                ("GdiJobs[AdmissionGdiJobCounters];}", "GdiJobs[AdmissionGdiJobCounters],GdiBounce[AdmissionGdiBounceCounters];}"),
                ("typedef struct {ADMISSION_G3_STATE *State;BOOLEAN Poisoned;", "typedef struct {ADMISSION_G3_STATE *State;struct _MEMORY *BounceMemory;BOOLEAN Poisoned,BounceMapped;")):
            self.assertEqual(shim.count(old), 1)
            shim = shim.replace(old, new)
        funcs = funcs.replace("typedef struct {MDL *Pages;", "typedef struct _MEMORY {MDL *Pages;")
        # once with a window larger than every surface here, once with windows that end inside rows
        for windows, bytes_ in ((1, "0x40000u"), (8, "0x3000u")):
            with self.subTest(windows=windows):
                window = ("#undef ADMISSION_GDI_BOUNCE_WINDOW_BYTES\n#define ADMISSION_GDI_BOUNCE_WINDOW_BYTES %s\n"
                          "#define WINDOWS %d\n" % (bytes_, windows))
                self.run_c(shim.replace("@@FUNCS@@", window + funcs) + COPY_MAIN)

    def test_the_arena_comes_and_goes(self):
        source = (RENDER / "src/gpuva_g3_windows.c").read_text()
        self.run_c(ARENA.replace("@@FUNCS@@", "\n".join(static(source, n) for n in (
            "AdmissionGdiBounceFree", "AdmissionGdiBounceAllocate",
            "AdmissionG3GdiBounceMapLocked", "AdmissionG3GdiBounceEnsure"))))


if __name__ == "__main__":
    unittest.main()
