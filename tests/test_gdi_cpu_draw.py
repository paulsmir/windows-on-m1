"""The CPU draws a GDI job the GPU cannot take, through Windows' page tables.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a surface whose 4 KiB pages do not form whole 16 KiB groups (the GPU has no
  mapping of it) drawn at a wrong address, or in part;
- a system page used through its aperture address instead of its real one;
- a write through a read-only page;
- a kernel mapping left behind, or used after it was removed;
- a write into pages Windows may have given away: a process whose page table
  update was refused (Windows was told SUCCESS), a graph left half changed, a
  context whose new root was refused, or one that is being closed;
- the graph lock held for the whole job (page table updates of every process
  wait for it), or a mapping of one slice used in the next: Windows may have
  moved the page, or taken the tables away, in between;
- a job without an end: past the time limit it stops, and says what is missing;
- a job drawn twice, by the CPU and then by the GPU (Skip).
Runs the production bodies with the real drawer.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from g3_vidmm_replay import body

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"
SHARED = ROOT / "drivers/apple-agx/shared"

FIXTURE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "render_gdi_job.h"
#include "apple_agx_gpuva_g3_graph.h"
#include "apple_agx_gpuva_g3_translation.h"
typedef unsigned UINT, ULONG; typedef int LONG; typedef unsigned long long ULONGLONG;
typedef long long LONGLONG; typedef size_t SIZE_T; typedef uintptr_t ULONG_PTR;
typedef int NTSTATUS, BOOLEAN; typedef unsigned char *PUCHAR; typedef void *PVOID;
typedef union {LONGLONG QuadPart;} PHYSICAL_ADDRESS;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(x) ((x)>=0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER -1
#define STATUS_INVALID_ADDRESS -2
#define STATUS_INSUFFICIENT_RESOURCES -3
#define MAXULONGLONG 0xffffffffffffffffULL
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define _Use_decl_annotations_
#define RtlZeroMemory(p,n) memset(p,0,n)
#define KeMemoryBarrier() ((void)0)
#define MmCached 1
#define ADMISSION_MEMORY_APERTURE_SEGMENT 1u
#define ADMISSION_MEMORY_LOCAL_SEGMENT 2u
#define ADMISSION_MEMORY_POOL_SEGMENT 3u
#define ADMISSION_PAGING_LOCAL_RUN_MAX 0x200000u
#define InterlockedIncrement(p) (++*(p))
#define InterlockedExchange(p,v) (*(p)=(v))
#define InterlockedExchangeAdd(p,v) (*(p)+=(v))
typedef struct {void *CpuAddress;ULONGLONG GuestIpaAddress,Bytes;} ADMISSION_SCANOUT_MEMORY_VIEW;
typedef struct _SHADOW {struct _SHADOW *Next;ULONGLONG BrokerIpa;APPLE_AGX_GPUVA_G3_LOGICAL_PTE *LogicalPtes;} ADMISSION_G3_TABLE_SHADOW;
typedef struct {void *GpuvaG3State;struct {int Aperture;} Memory;volatile LONG GdiJobs[AdmissionGdiJobCounters];} ADMISSION_CONTEXT;
/* The real one runs in tests/g3_table_copy_cases.c. */
#define AdmissionG3NoteLocalWrite(a,i,s,b) ((void)0)
typedef struct {ADMISSION_CONTEXT *Adapter;int Lock;} ADMISSION_G3_STATE;
typedef struct {ADMISSION_G3_STATE *State;BOOLEAN Poisoned;struct {int Created,Uncertain;ULONGLONG RootIpa;APPLE_AGX_GPUVA_G3_NODE *Parents;} Graph;ADMISSION_G3_TABLE_SHADOW *TableShadows;} ADMISSION_G3_PROCESS;
typedef struct {void *GpuvaG3Process;ULONGLONG GpuvaG3RootIpa;BOOLEAN GpuvaG3Poisoned,GpuvaG3Closing;} ADMISSION_RENDER_CONTEXT;
#define LOCAL 0x900000000ULL
#define SYSTEM 0x40000000ULL
#define APERTURE 0x7000000ULL /* where the aperture segment says they are */
static unsigned char local[0x40000] __attribute__((aligned(4096)));
static unsigned char pool[0x4000] __attribute__((aligned(4096)));
static unsigned char sys[0x20000] __attribute__((aligned(4096)));
static unsigned char window[8][4096] __attribute__((aligned(4096))); /* live mappings */
static int busy[8], maps, receipts;
static ULONGLONG at[8], now, tick;
typedef union {LONGLONG QuadPart;} LARGE_INTEGER;
/* In microseconds; each look at the clock takes `tick`. */
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f){LARGE_INTEGER t;if(f)f->QuadPart=1000000;now+=tick;t.QuadPart=(LONGLONG)now;return t;}
/* A mapping is a copy that is written back at unmap: a leak loses pixels. */
static void *MmMapIoSpace(PHYSICAL_ADDRESS pa,SIZE_T n,int cache){
 ULONGLONG o=(ULONGLONG)pa.QuadPart-SYSTEM;
 assert(cache==MmCached && n==4096 && o+n<=sizeof(sys));
 for(int i=0;i<8;++i) if(!busy[i]){busy[i]=1;at[i]=o;++maps;memcpy(window[i],sys+o,4096);return window[i];}
 return NULL;
}
static void MmUnmapIoSpace(void *p,SIZE_T n){
 for(int i=0;i<8;++i) if(p==window[i]){assert(busy[i] && n==4096);memcpy(sys+at[i],p,4096);memset(p,0xdd,4096);busy[i]=0;return;}
 assert(!"unmap");
}
static ULONGLONG taken, held; /* the longest time under the lock */
static unsigned gaps;static int *lock;
static void (*meanwhile)(void); /* what others do in a gap */
static void ExAcquireFastMutex(int *p){assert(!*p);*p=1;lock=p;taken=now;}
static void ExReleaseFastMutex(int *p){assert(*p);*p=0;for(int i=0;i<8;++i)assert(!busy[i]);if(now-taken>held)held=now-taken;}
static void KeStallExecutionProcessor(UINT us){assert(us && us<=50 && !*lock);++gaps;if(meanwhile)meanwhile();}
static NTSTATUS AdmissionMemoryRuntimeLocalView(ADMISSION_CONTEXT *a,ADMISSION_SCANOUT_MEMORY_VIEW *v){(void)a;v->CpuAddress=local;v->GuestIpaAddress=LOCAL;v->Bytes=sizeof(local);return 0;}
static int AdmissionMemoryPoolView(ADMISSION_CONTEXT *a,ADMISSION_SCANOUT_MEMORY_VIEW *v){(void)a;v->CpuAddress=pool;v->GuestIpaAddress=0xa00000000ULL;v->Bytes=sizeof(pool);return 1;}
enum {AppleAgxSoftwareApertureOk};
static int AppleAgxSoftwareApertureResolve(int *a,ULONGLONG ipa,ULONGLONG *out){(void)a;assert(ipa>=APERTURE);*out=ipa-APERTURE+SYSTEM;return 0;}
static void AdmissionRecordGdiJobs(ADMISSION_CONTEXT *a){(void)a;++receipts;}
@@FUNCS@@
#define W 512u
#define H 16u
#define DST 0x100000ULL
#define SRC 0x200000ULL
static APPLE_AGX_GPUVA_G3_LOGICAL_PTE ptes[8192];
static int sees(void *o,unsigned i,int write,APPLE_AGX_GDI_SURFACE_VIEW *v){
 (void)o;(void)write;memset(v,0,sizeof(*v));
 v->Va=i?SRC:DST;v->Bytes=W*4u*H;v->Width=W;v->Height=H;v->Pitch=W*4u;v->BytesPerPixel=4;return i<2;
}
static void map(ULONGLONG va,ULONGLONG ipa,UINT segment,UINT flags){
 APPLE_AGX_GPUVA_G3_LOGICAL_PTE *p=&ptes[(va>>12)&8191];
 p->GuestIpa=ipa;p->SegmentId=segment;p->Flags=flags;
}
static ADMISSION_G3_PROCESS process;
static unsigned char spare[4096] __attribute__((aligned(4096)));
/* Page 7 moves from system memory to local memory; its old frame has a new owner. */
static void moves(void){
 if(gaps!=1) return;
 memcpy(local+0x7000,sys+((7*3u)%8u)*4096,4096);memset(sys+((7*3u)%8u)*4096,0x77,4096);
 map(DST+7*4096ULL,LOCAL+0x7000,2,APPLE_AGX_GPUVA_G3_VALID|APPLE_AGX_GPUVA_G3_WRITE);
}
static unsigned char before[sizeof(sys)];
static void refused(void){if(gaps==1){process.Poisoned=1;memcpy(before,sys,sizeof(sys));memcpy(spare,local+0x5000,4096);}}
int main(void){
 ADMISSION_CONTEXT adapter={0};ADMISSION_G3_STATE state={&adapter,0};
 APPLE_AGX_GPUVA_G3_NODE middle={0},root={0};ADMISSION_G3_TABLE_SHADOW shadow={NULL,3,ptes};
 ADMISSION_RENDER_CONTEXT context={&process,1,0,0};
 static ADMISSION_GDI_SUBMISSION s,fresh;APPLE_AGX_GDI_TRANSLATION t;
 APPLE_AGX_GDI_JOB_RECT full={0,0,(int)W,(int)H};APPLE_AGX_GDI_CMD cmd;
 unsigned i,cursor=0,done;
 const UINT RW=APPLE_AGX_GPUVA_G3_VALID|APPLE_AGX_GPUVA_G3_WRITE;
 adapter.GpuvaG3State=&state;
 middle.Ipa=2;middle.AuxIpa=3;root.Ipa=1;root.AuxIpa=2;root.Next=&middle;
 process.State=&state;process.Graph.Created=1;process.Graph.RootIpa=1;process.Graph.Parents=&root;process.TableShadows=&shadow;
 /* The destination's 8 pages lie scattered: system pages through the aperture
  * and directly, local memory, the pool. The source is read-only. */
 for(i=0;i<8;++i){
  if(i==2) map(DST+i*4096ULL,LOCAL+0x5000,2,RW);
  else if(i==3) map(DST+i*4096ULL,0xa00000000ULL+0x1000,3,RW);
  else if(i==4) map(DST+i*4096ULL,SYSTEM+0x9000,0,RW);
  else map(DST+i*4096ULL,APERTURE+((i*3u)%8u)*4096ULL,1,RW);
  map(SRC+i*4096ULL,LOCAL+0x10000+(7u-i)*4096ULL,2,APPLE_AGX_GPUVA_G3_VALID);
  for(unsigned k=0;k<1024;++k) ((unsigned*)(local+0x10000+(7u-i)*4096))[k]=i*1024u+k+1u;
 }
#define PAGE(i) ((unsigned*)((i)==2?local+0x5000:(i)==3?pool+0x1000:(i)==4?sys+0x9000:sys+(((i)*3u)%8u)*4096))
 memset(&cmd,0,sizeof(cmd));cmd.OpCode=APPLE_AGX_GDI_OP_BITBLT;cmd.CommandSize=sizeof(cmd);
 cmd.u.BitBlt.Src=cmd.u.BitBlt.Dst=full;cmd.u.BitBlt.NumSubRects=1;cmd.u.BitBlt.SubRects=&full;
 cmd.u.BitBlt.SrcIndex=1;cmd.u.BitBlt.Rop=@@SRCCOPY@@;cmd.u.BitBlt.SrcPitch=cmd.u.BitBlt.DstPitch=W*4u;
 assert(AppleAgxGdiTranslate(&cmd,sizeof(cmd),sees,NULL,&cursor,&fresh.Job,&t) && fresh.Job.OpCount==1 && !t.Refused);
 fresh.ContextToken=(ULONGLONG)(uintptr_t)&context;
#define DRAW() (s=fresh,AdmissionGpuvaG3DrawGdi(&adapter,&s))
#define CHECK(page) for(unsigned k=0;k<1024;++k) assert(PAGE(page)[k]==(page)*1024u+k+1u)
#define NOLEAK() do{for(unsigned k=0;k<8;++k)assert(!busy[k]);assert(!state.Lock);}while(0)
 DRAW();NOLEAK();
 for(i=0;i<8;++i) CHECK(i);
 assert(maps==6 && s.Job.Ops[0].Skip==1u && adapter.GdiJobs[AdmissionGdiJobCpu]==1 &&
        adapter.GdiJobs[AdmissionGdiJobLost]==0 && receipts==1);
 /* A read-only and a missing page: exactly their pixels stay, and count. */
 memset(sys,0,sizeof(sys));memset(local+0x5000,0,4096);memset(pool,0,sizeof(pool));
 map(DST+2*4096ULL,LOCAL+0x5000,2,APPLE_AGX_GPUVA_G3_VALID);map(DST+5*4096ULL,0,0,0);
 DRAW();NOLEAK();
 for(i=0;i<8;++i) if(i==2||i==5) for(unsigned k=0;k<1024;++k) assert(!PAGE(i)[k]); else CHECK(i);
 assert(adapter.GdiJobs[AdmissionGdiJobCpuPixelsLost]==2048 && adapter.GdiJobs[AdmissionGdiJobLost]==1 &&
        adapter.GdiJobs[AdmissionGdiJobLostWhy]==ADMISSION_GDI_LOST_PIXELS);
 /* Time is over after some pages: it returns, and the rest is counted. */
 map(DST+2*4096ULL,LOCAL+0x5000,2,RW);map(DST+5*4096ULL,APERTURE+7*4096ULL,1,RW);
 memset(sys,0,sizeof(sys));memset(local+0x5000,0,4096);memset(pool,0,sizeof(pool));
 tick=ADMISSION_GDI_CPU_LIMIT_MS*1000u/3u;DRAW();NOLEAK();tick=0;
 for(done=i=0;i<8;++i) for(unsigned k=0;k<1024;++k) done+=PAGE(i)[k]!=0;
 assert(done>0 && done<8*1024 && adapter.GdiJobs[AdmissionGdiJobCpuPixelsLost]==(LONG)(2048+8*1024-done));
 /* Slices: every look at the clock ends one. Nothing is lost, nothing is
  * drawn twice at an old place, and nobody waits longer than a slice. */
 adapter.GdiJobs[AdmissionGdiJobLost]=adapter.GdiJobs[AdmissionGdiJobCpuPixelsLost]=0;
 memset(sys,0,sizeof(sys));memset(local+0x5000,0,4096);memset(pool,0,sizeof(pool));
 gaps=0;held=0;meanwhile=moves;tick=ADMISSION_GDI_CPU_SLICE_US;DRAW();NOLEAK();tick=0;meanwhile=NULL;
 assert(gaps>=3 && held<=2u*ADMISSION_GDI_CPU_SLICE_US && !adapter.GdiJobs[AdmissionGdiJobLost]);
 for(i=0;i<7;++i) CHECK(i);
 for(unsigned k=0;k<1024;++k) assert(((unsigned*)(local+0x7000))[k]==7*1024u+k+1u && PAGE(7)[k]==0x77777777u);
 map(DST+7*4096ULL,APERTURE+((7*3u)%8u)*4096ULL,1,RW);
 /* An update is refused in a gap: not one byte more, and the rest is lost. */
 gaps=0;meanwhile=refused;tick=ADMISSION_GDI_CPU_SLICE_US;DRAW();NOLEAK();tick=0;meanwhile=NULL;
 assert(gaps==1 && !memcmp(before,sys,sizeof(sys)) && !memcmp(spare,local+0x5000,4096) &&
        adapter.GdiJobs[AdmissionGdiJobLost]==1 && adapter.GdiJobs[AdmissionGdiJobCpuPixelsLost]>0 &&
        adapter.GdiJobs[AdmissionGdiJobLostWhy]==ADMISSION_GDI_LOST_CONTEXT && s.Job.Ops[0].Skip==1u);
 /* The tables are not Windows' any more: not one page is touched. */
 memset(sys,0,sizeof(sys));memset(local+0x5000,0,4096);memset(pool,0,sizeof(pool));
 adapter.GdiJobs[AdmissionGdiJobLost]=0;
 for(i=0;i<4;++i){
  const LONG cpu=adapter.GdiJobs[AdmissionGdiJobCpu];const int before=maps;
  process.Poisoned=i==0;process.Graph.Uncertain=i==1;context.GpuvaG3Closing=i==2;
  if(i==3){context.GpuvaG3Poisoned=1;context.GpuvaG3RootIpa=0;}
  adapter.GdiJobs[AdmissionGdiJobLostWhy]=0;DRAW();NOLEAK();
  assert(adapter.GdiJobs[AdmissionGdiJobLostWhy]==ADMISSION_GDI_LOST_CONTEXT &&
         adapter.GdiJobs[AdmissionGdiJobLost]==(LONG)i+1 && maps==before && adapter.GdiJobs[AdmissionGdiJobCpu]==cpu);
  for(unsigned p=0;p<8;++p) for(unsigned k=0;k<1024;++k) assert(!PAGE(p)[k]);
 }
 process.Graph.Uncertain=context.GpuvaG3Closing=0;
 /* A reset of the GPU poisons the context alone: its tables are good. */
 context.GpuvaG3RootIpa=1;DRAW();NOLEAK();for(i=0;i<8;++i) CHECK(i);
 context.GpuvaG3Poisoned=0;adapter.GdiJobs[AdmissionGdiJobLost]=2;
 /* The context lost its process: nothing to draw in, no crash. */
 context.GpuvaG3Process=NULL;DRAW();NOLEAK();
 assert(adapter.GdiJobs[AdmissionGdiJobLostWhy]==ADMISSION_GDI_LOST_CONTEXT && adapter.GdiJobs[AdmissionGdiJobLost]==3);
 puts("gdi cpu draw: PASS");return 0;
}
'''


class GdiCpuDraw(unittest.TestCase):
    def test_draws_through_windows_page_tables(self):
        source = (RENDER / "src/gpuva_g3_paging_windows.c").read_text()
        state = "typedef struct _ADMISSION_G3_GDI_CPU {" + source.split(
            "typedef struct _ADMISSION_G3_GDI_CPU {", 1)[1].split(
            "} ADMISSION_G3_GDI_CPU;", 1)[0] + "} ADMISSION_G3_GDI_CPU;\n"
        page = re.search(r"static unsigned char \*AdmissionG3GdiCpuPage\(.*?^}",
                         source, re.S | re.M).group(0)
        funcs = "\n".join(body(source, n) for n in (
            "AdmissionG3FindPagingEdge", "AdmissionG3ResolveLogicalVa",
            "AdmissionG3SnapshotAperture", "AdmissionG3MapPagingIpa"))
        current = re.search(r"static BOOLEAN AdmissionG3GdiTableCurrent\(.*?^}",
                            source, re.S | re.M).group(0)
        stop = re.search(r"static int AdmissionG3GdiCpuStop\(.*?^}",
                         source, re.S | re.M).group(0)
        funcs += state + page + "\n" + stop + "\n" + \
            current + "\n" + \
            body(source, "AdmissionG3DrawGdiLocked") + \
            "\n" + body(source, "AdmissionGpuvaG3DrawGdi")
        code = FIXTURE.replace("@@FUNCS@@", funcs).replace("@@SRCCOPY@@", "1")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "t.c").write_text(code)
            built = subprocess.run(
                [os.environ.get("CC", "clang"), "-O1", "-std=c11", "-Wall", "-Wextra",
                 "-Werror", "-fsanitize=address,undefined", "-I", str(RENDER / "include"),
                 "-I", str(SHARED / "include"), str(path / "t.c"),
                 str(SHARED / "src/apple_agx_gdi_job.c"),
                 str(SHARED / "src/apple_agx_cdm.c"), "-o", str(path / "t")],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-6000:])
            ran = subprocess.run([str(path / "t")], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr[-4000:])


if __name__ == "__main__":
    unittest.main()
