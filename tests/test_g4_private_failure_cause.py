"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP1979's ACQUIRE receipt said Poisoned=1 but discarded the already-recorded
first poison site, leaving a downstream E_INVALIDARG mistaken for a bad scene
request. Execute the actual capture function: it must retain that cause
without overwriting the first failure. P2a (v3): the receipt also
carries the process limit L, this request's scene units S, the reserve R and
the pool's decision, with EXP3194's 2560x1600 4x scene (16 units, L 322).
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_umd_staging_write_watch import function

ROOT = Path(__file__).resolve().parents[1]
D = ROOT / 'drivers/apple-agx'

class PrivateFailureCause(unittest.TestCase):
    def test_real_capture_retains_first_poison_site(self):
        capture = function((D/'render-admission/src/gpuva_g3_windows.c').read_text(),
                           'AdmissionG3CapturePrivateFailure')
        code = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include "apple_agx_g3_private_failure.h"
#include "apple_agx_g3_private_abi.h"
#include "apple_agx_g4_submit.h"
typedef unsigned UINT;
typedef unsigned long long ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef void *HANDLE;
typedef int NTSTATUS, BOOLEAN;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((s)>=0)
#define RtlZeroMemory(p,n) memset(p,0,n)
#define RtlCopyMemory memcpy
#define APPLE_AGX_G3_PRIVATE_UNITS 1024u
#define APPLE_AGX_G3_PROCESS_UNITS 246u
#define APPLE_AGX_G3_PRIVATE_UNIT 0x10000u
#define APPLE_AGX_G3_PRIVATE_HEAP_BLOCKS 32u
#define APPLE_AGX_G3_PRIVATE_HEAP_BLOCK 0x20000u
#define APPLE_AGX_G3_SCENE_WINDOW 16u
#define APPLE_AGX_G3_PROCESS_RESERVE_UNITS 82u
#define HandleToULong(p) ((UINT)(uintptr_t)(p))
#define KeMemoryBarrier() ((void)0)
static HANDLE PsGetCurrentProcessId(void){return (HANDLE)9780;}
static int InterlockedCompareExchange(int *p,int n,int old){int r=*p;if(r==old)*p=n;return r;}
static void InterlockedExchange(int *p,int n){*p=n;}
typedef struct {UINT GlobalUnits,OwnerUnits,LargestFreeUnits;} APPLE_AGX_G3_PRIVATE_POOL_STATS;
typedef struct {UINT Predicate,FailedRange;APPLE_AGX_G3_PRIVATE_POOL_STATS Stats;} APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC;
typedef struct S {struct S *Next;HANDLE Context;UINT Queued,ReleaseRequested,Quarantined;} ADMISSION_G3_PRIVATE_SCENE;
typedef struct {struct {ULONGLONG ProcessId,RootIpa,LeaseToken;UINT Uncertain,JobInFlight;} Graph;
 ULONGLONG PrivateVa;struct {ULONGLONG Generation;UINT Blocks;} PrivateManager;
 UINT Poisoned,PoisonSite;ADMISSION_G3_PRIVATE_SCENE *PrivateScenes;} ADMISSION_G3_PROCESS;
typedef struct {struct {ULONGLONG Owner;} Blocks[APPLE_AGX_G3_PRIVATE_UNITS];} APPLE_AGX_G3_PRIVATE_POOL;
static UINT AppleAgxG3PrivateDecide(const APPLE_AGX_G3_PRIVATE_POOL *pool,ULONGLONG owner,UINT count){
 (void)pool;return owner==19 && count==16 ? 4u : 0u;}
typedef struct {APPLE_AGX_G3_PRIVATE_POOL PrivatePool;} ADMISSION_G3_STATE;
static UINT AppleAgxG3PrivateOwnerLimit(const APPLE_AGX_G3_PRIVATE_POOL *pool,ULONGLONG owner){
 (void)pool;return owner==19 ? 322u : 246u;}
typedef struct {int G3PrivateFailureClaim;APPLE_AGX_G3_PRIVATE_FAILURE G3PrivateFailure;} ADMISSION_CONTEXT;
typedef struct {HANDLE hKmdProcessHandle,hContext,hDevice;} DXGKARG_ESCAPE;
static void AppleAgxG3PrivatePoolStats(APPLE_AGX_G3_PRIVATE_POOL *pool,ULONGLONG owner,APPLE_AGX_G3_PRIVATE_POOL_STATS *s){
 (void)pool;(void)owner;memset(s,0,sizeof(*s));}
@@CAPTURE@@
int main(void) {
 ADMISSION_CONTEXT a={0};static ADMISSION_G3_STATE s;ADMISSION_G3_PROCESS p;memset(&p,0,sizeof(p));
 DXGKARG_ESCAPE e={0};APPLE_AGX_G3_PRIVATE_REQUEST q={0};UINT required[9]={0};
 q.Operation=APPLE_AGX_G3_PRIVATE_ACQUIRE;q.Width=512;q.Height=256;
 q.UtileWidth=q.UtileHeight=32;q.Layers=q.Samples=1;
 p.Poisoned=1;p.PoisonSite=0x0026059fu;p.Graph.ProcessId=19;
 assert(sizeof(a.G3PrivateFailure)==256);
 /* EXP3194: page list, block list, heap, then 2+1+1+10+1+1 scene units. */
 {const UINT units[9]={1,1,64,2,1,1,10,1,1};for(int i=0;i<9;++i)required[i]=units[i]*0x10000u;}
 assert(AdmissionG3CapturePrivateFailure(&a,&s,&p,&e,&q,required,1,-1,0,0,~0u,0,0));
 assert(a.G3PrivateFailure.Reserved==0x0026059fu);
 assert(a.G3PrivateFailure.Version==4 && !a.G3PrivateFailure.AskedUnits);
 assert(a.G3PrivateFailure.FreeRuns==1);
 assert(a.G3PrivateFailure.SceneUnits==16 && a.G3PrivateFailure.WantedLimitUnits==66+16*16);
 assert(a.G3PrivateFailure.OwnerLimitUnits==322 && a.G3PrivateFailure.ReserveUnits==82);
 assert(a.G3PrivateFailure.ReserveDecision==4u);
 assert(a.G3PrivateFailure.Poisoned==1 && !a.G3PrivateFailure.GraphUncertain);
 assert(a.G3PrivateFailure.Width==512 && a.G3PrivateFailure.UtileWidth==32);
 p.PoisonSite=99;
 assert(!AdmissionG3CapturePrivateFailure(&a,&s,&p,&e,&q,required,1,-1,0,0,~0u,0,0));
 assert(a.G3PrivateFailure.Reserved==0x0026059fu);
 a.G3PrivateFailureClaim=0;p.Poisoned=0;p.PoisonSite=0;
 assert(AdmissionG3CapturePrivateFailure(&a,&s,&p,&e,&q,required,5,-1,0,0,~0u,0,0));
 assert(!a.G3PrivateFailure.Reserved);
 /* v4, EXP3386: the length of what was refused, and into how many runs the
  * free units had fallen. The heap of a new process, a grown heap, a range. */
 {APPLE_AGX_G3_PRIVATE_PREPARE_DIAGNOSTIC d={3u,2u,{645u,6u,46u}};
 q.Width=2560;q.Height=1600;
 for(int i=0;i<1024;++i) s.PrivatePool.Blocks[i].Owner=i%100<60;
#define ASKED(b,t) (a.G3PrivateFailureClaim=0,\
  AdmissionG3CapturePrivateFailure(&a,&s,&p,&e,&q,required,b,-1,t,0,~0u,&d,0) ?\
  a.G3PrivateFailure.AskedUnits : ~0u)
 assert(ASKED(11,0)==64 && a.G3PrivateFailure.FreeRuns==10);
 assert(a.G3PrivateFailure.LargestFreeUnits==46);
 d.FailedRange=6;assert(ASKED(11,0)==10);
 p.PrivateManager.Blocks=8;assert(ASKED(14,0)==48);
 d.Predicate=0;assert(ASKED(9,2)==1 && ASKED(9,4)==0 && ASKED(12,0)==0);}
 return 0;
}
'''.replace('@@CAPTURE@@',capture)
        with tempfile.TemporaryDirectory() as tmp:
            src=Path(tmp)/'capture.c';src.write_text(code)
            for lang,std in [('c','c11'),('c++','c++17')]:
                exe=Path(tmp)/('capture-'+std)
                built=subprocess.run(['clang','-x',lang,'-std='+std,'-Wall','-Wextra','-Werror',
                    '-Wno-missing-field-initializers','-fsanitize=address,undefined',
                    '-I',str(D/'shared/include'),str(src),'-o',str(exe)],capture_output=True,text=True)
                self.assertEqual(built.returncode,0,built.stdout+built.stderr)
                run=subprocess.run([str(exe)],capture_output=True,text=True)
                self.assertEqual(run.returncode,0,run.stdout+run.stderr)
