"""Cross-process cache pressure must reclaim only proven idle released storage."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_g3_private_scene_cache_lru import function

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'drivers/apple-agx/render-admission/src/gpuva_g3_windows.c'
PROGRAM = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "apple_agx_g3_private_pool.h"
typedef unsigned char UCHAR; typedef unsigned UINT, ULONG; typedef unsigned long long ULONGLONG;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY;
#define CONTAINING_RECORD(p,t,f) ((t *)((char *)(p)-offsetof(t,f)))
enum {ADMISSION_G3_PRIVATE_STAT_PRESSURE=3};
typedef struct { int GpuvaG3Closing; } CONTEXT;
typedef struct SCENE {struct SCENE *Next; CONTEXT *Context;
 unsigned Cached,Queued,Submitting,Quarantined,Reported,ReleaseRequested;
 ULONGLONG CachedAt; struct {APPLE_AGX_G3_PRIVATE_EXTENT Extents[6];} Storage; int Released;
} ADMISSION_G3_PRIVATE_SCENE;
typedef struct STATE {LIST_ENTRY Processes; ULONGLONG PrivateStats[16];
 struct {ULONG EvictGrown,GrownInWindow;ULONGLONG GrownWindow,GrownEvicted,GrownRefused;} SceneFit;
 ULONG PrivatePressure[12]; APPLE_AGX_G3_PRIVATE_POOL PrivatePool;} ADMISSION_G3_STATE;
typedef struct PROC {LIST_ENTRY Link; ADMISSION_G3_STATE *State;
 ADMISSION_G3_PRIVATE_SCENE *PrivateScenes; int Poisoned; ULONG OsProcessId;
 struct {int Uncertain,JobInFlight,LeaseToken,Created; ULONGLONG ProcessId,RootIpa;} Graph;
} ADMISSION_G3_PROCESS;
typedef struct {int unused;} ADMISSION_BACKEND_MEMORY_VIEW;
static int refuse_release; static ULONGLONG clock_100ns=1;
static ULONGLONG KeQueryInterruptTime(void){return clock_100ns;}
static BOOLEAN AdmissionG3PrivateReleaseScene(ADMISSION_G3_PROCESS *p,
 ADMISSION_G3_PRIVATE_SCENE *s,ADMISSION_BACKEND_MEMORY_VIEW *v) {
 (void)v; if(refuse_release) return FALSE;
 assert(!p->Poisoned && !p->Graph.Uncertain && !p->Graph.JobInFlight && !p->Graph.LeaseToken);
 assert(s->Cached && s->Reported && s->ReleaseRequested && !s->Queued && !s->Submitting && !s->Quarantined);
 assert(AppleAgxG3PrivateFree(&p->State->PrivatePool,p->Graph.ProcessId,&s->Storage.Extents[0]));
 ADMISSION_G3_PRIVATE_SCENE **link=&p->PrivateScenes;
 while(*link!=s) link=&(*link)->Next;
 *link=s->Next;s->Released=1;return TRUE;
}
@@FUNCTIONS@@
static ADMISSION_G3_STATE st;
/* Requests above the 246-unit base (a game's limit is raised to its largest
 * render x 16, e.g. 322): idle scenes of others are taken only when that cures
 * the refusal, and only a few a second, so the compositor does not map its
 * scenes anew frame after frame. */
static void grown(void) {
 enum {U=0x10000u,DWM=40};
 static ADMISSION_G3_STATE t; static ADMISSION_G3_PRIVATE_SCENE s[DWM];
 ADMISSION_G3_PROCESS game={0},dwm={0}; CONTEXT ctx={0}; ADMISSION_BACKEND_MEMORY_VIEW view={0};
 APPLE_AGX_G3_PRIVATE_EXTENT e,held[4],mine; APPLE_AGX_G3_PRIVATE_POOL_STATS f;
 unsigned i,taken=0,frame;
 t.Processes.Flink=&game.Link;game.Link.Flink=&dwm.Link;dwm.Link.Flink=&t.Processes;
 game.State=dwm.State=&t;game.Graph.Created=dwm.Graph.Created=1;
 game.Graph.ProcessId=1;dwm.Graph.ProcessId=2;t.SceneFit.EvictGrown=1;
 for(i=0;i<4;++i) assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,1,60*U,&held[i])); /* 240 */
 assert(AppleAgxG3PrivateRaiseOwnerLimit(&t.PrivatePool,1,322)==322);
#define REFUSED() (assert(!AppleAgxG3PrivateAllocate(&t.PrivatePool,1,10*U,&mine)),\
  AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f),AdmissionG3PrivateEvictPressure(&game,&view,10*U,FALSE,FALSE,&f))
 /* The compositor: 40 idle scenes of 10; others hold 300. 84 units stay free
  * in one run, yet the reserve (10 + 82) refuses: one scene cures it. */
 for(i=0;i<DWM;++i) {
  assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,2+(i>=20)*7,10*U,&s[i].Storage.Extents[0]));
  s[i].Context=&ctx;s[i].Cached=s[i].Reported=s[i].ReleaseRequested=1;s[i].CachedAt=i+1;
  if(i<20) {s[i].Next=dwm.PrivateScenes;dwm.PrivateScenes=&s[i];}
 }
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,7,120*U,&e));
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,8,120*U,&e));
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,8,60*U,&e));
 AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f);
 assert(1024-f.GlobalUnits==84 && f.LargestFreeUnits==84);
 t.SceneFit.EvictGrown=0;assert(!REFUSED() && !s[0].Released);t.SceneFit.EvictGrown=1;
 assert(REFUSED() && s[0].Released && !s[1].Released);
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,1,10*U,&mine));
 assert(AppleAgxG3PrivateFree(&t.PrivatePool,1,&mine));
 /* 60 frames in a second: the game frees and asks again, the compositor takes
  * its place back each time. It loses 8 scenes, not 60. */
 t.SceneFit=(typeof(t.SceneFit)){1,0,0,0,0};clock_100ns=20000000;
 s[0].Released=0;s[0].Next=dwm.PrivateScenes;dwm.PrivateScenes=&s[0];
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,2,10*U,&s[0].Storage.Extents[0]));
 for(frame=0;frame<60;++frame) {
  clock_100ns+=160000;
  if(!REFUSED()) continue;
  ++taken;
  for(i=0;i<20;++i) if(s[i].Released) {
   assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,2,10*U,&s[i].Storage.Extents[0]));
   s[i].Released=0;s[i].CachedAt=100+frame;s[i].Next=dwm.PrivateScenes;dwm.PrivateScenes=&s[i];
  }
 }
 assert(taken==8 && t.SceneFit.GrownEvicted==8 && t.SceneFit.GrownRefused==52);
 clock_100ns+=10000000; /* the next second */
 /* No cure: all idle scenes together are too few. None is touched. */
 dwm.PrivateScenes=NULL;
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,9,10*U,&e));
 dwm.PrivateScenes=&s[5];s[5].Next=NULL;assert(!s[5].Released);
 assert(!REFUSED() && !s[5].Released);
 /* The process's own limit is no pressure. */
 dwm.PrivateScenes=&s[5];s[5].Next=&s[6];s[6].Next=NULL;
 f.OwnerUnits=320;f.LargestFreeUnits=0;
 assert(!AdmissionG3PrivateEvictPressure(&game,&view,10*U,FALSE,FALSE,&f) && !s[5].Released && !s[6].Released);
}
/* The scene that cures the request is taken, not the oldest one: units are free
 * in total, but only the newest scene lies beside a gap that becomes a run. */
static void in_the_way(void) {
 enum {U=0x10000u};
 static ADMISSION_G3_STATE t; static ADMISSION_G3_PRIVATE_SCENE s[2];
 ADMISSION_G3_PROCESS game={0},dwm={0}; CONTEXT ctx={0}; ADMISSION_BACKEND_MEMORY_VIEW view={0};
 APPLE_AGX_G3_PRIVATE_EXTENT e,gap[8],mine; APPLE_AGX_G3_PRIVATE_POOL_STATS f; unsigned i;
 t.Processes.Flink=&game.Link;game.Link.Flink=&dwm.Link;dwm.Link.Flink=&t.Processes;
 game.State=dwm.State=&t;game.Graph.Created=dwm.Graph.Created=1;
 game.Graph.ProcessId=1;dwm.Graph.ProcessId=2;t.SceneFit.EvictGrown=1;
#define TAKE(o,n,x) assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,o,(n)*U,x))
 for(i=0;i<4;++i) TAKE(1,60,&e);
 assert(AppleAgxG3PrivateRaiseOwnerLimit(&t.PrivatePool,1,322)==322);
 TAKE(2,10,&s[0].Storage.Extents[0]);TAKE(7,10,&e);
 for(i=0;i<8;++i) {TAKE(9,15,&gap[i]);if(i<7) TAKE(7,5,&e);}
 TAKE(2,10,&s[1].Storage.Extents[0]);TAKE(7,5,&e);
 for(i=0;i<4;++i) TAKE(10+i,120,&e);
 TAKE(14,110,&e);
 for(i=0;i<8;++i) assert(AppleAgxG3PrivateFree(&t.PrivatePool,9,&gap[i]));
 for(i=0;i<2;++i) {s[i].Context=&ctx;s[i].Cached=s[i].Reported=s[i].ReleaseRequested=1;s[i].CachedAt=i+1;}
 dwm.PrivateScenes=&s[0];s[0].Next=&s[1];
#define ASK() (assert(!AppleAgxG3PrivateAllocate(&t.PrivatePool,1,20*U,&mine)),\
  AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f),AdmissionG3PrivateEvictPressure(&game,&view,20*U,FALSE,FALSE,&f))
 AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f);assert(f.LargestFreeUnits==15);
 s[1].Queued=1;assert(!ASK() && !s[0].Released && !s[1].Released);s[1].Queued=0;
 assert(ASK() && s[1].Released && !s[0].Released && t.SceneFit.GrownEvicted==1);
 assert(AppleAgxG3PrivateAllocate(&t.PrivatePool,1,20*U,&mine));
}
/* Heap storage takes free units wherever they lie. Above the base only the
 * reserve can refuse it, and the oldest idle scenes that restore the reserve
 * are the cure, also when no run of the whole length can come of them. */
static void heap_split(void) {
 enum {U=0x10000u};
 static ADMISSION_G3_STATE t; static ADMISSION_G3_PRIVATE_SCENE s;
 ADMISSION_G3_PROCESS game={0},dwm={0}; CONTEXT ctx={0}; ADMISSION_BACKEND_MEMORY_VIEW view={0};
 APPLE_AGX_G3_PRIVATE_EXTENT e,gap[10]; APPLE_AGX_G3_PRIVATE_POOL_STATS f; unsigned i;
 t.Processes.Flink=&game.Link;game.Link.Flink=&dwm.Link;dwm.Link.Flink=&t.Processes;
 game.State=dwm.State=&t;game.Graph.Created=dwm.Graph.Created=1;
 game.Graph.ProcessId=1;dwm.Graph.ProcessId=2;t.SceneFit.EvictGrown=1;
 for(i=0;i<4;++i) TAKE(1,60,&e);
 assert(AppleAgxG3PrivateRaiseOwnerLimit(&t.PrivatePool,1,322)==322);
 TAKE(2,40,&s.Storage.Extents[0]);TAKE(7,4,&e);
 for(i=0;i<10;++i) {TAKE(9,10,&gap[i]);TAKE(7,10,&e);}
 for(i=0;i<4;++i) TAKE(10+i,120,&e);
 TAKE(14,60,&e);
 for(i=0;i<10;++i) assert(AppleAgxG3PrivateFree(&t.PrivatePool,9,&gap[i]));
 s.Context=&ctx;s.Cached=s.Reported=s.ReleaseRequested=1;s.CachedAt=1;dwm.PrivateScenes=&s;
 AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f);
 assert(f.GlobalUnits==924 && f.LargestFreeUnits==10); /* 48 + 82 units asked */
 assert(!AdmissionG3PrivateEvictPressure(&game,&view,48*U,FALSE,FALSE,&f) && !s.Released);
 assert(AdmissionG3PrivateEvictPressure(&game,&view,48*U,TRUE,FALSE,&f) && s.Released);
 AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f);
 assert(AppleAgxG3PrivateDecide(&t.PrivatePool,1,48)==APPLE_AGX_G3_POOL_DECISION_GREW);
}
/* A request that waits for the pool asks each few ms, here below the base. It
 * takes scenes of others only when that cures it, a few a second, and counts
 * no refusal: the compositor keeps its scenes meanwhile. */
static void waiting(void) {
 enum {U=0x10000u};
 static ADMISSION_G3_STATE t; static ADMISSION_G3_PRIVATE_SCENE s[12];
 ADMISSION_G3_PROCESS game={0},dwm={0}; CONTEXT ctx={0}; ADMISSION_BACKEND_MEMORY_VIEW view={0};
 APPLE_AGX_G3_PRIVATE_EXTENT e; APPLE_AGX_G3_PRIVATE_POOL_STATS f; unsigned i,taken=0;
 clock_100ns+=20000000;
 t.Processes.Flink=&game.Link;game.Link.Flink=&dwm.Link;dwm.Link.Flink=&t.Processes;
 game.State=dwm.State=&t;game.Graph.Created=dwm.Graph.Created=1;
 game.Graph.ProcessId=1;dwm.Graph.ProcessId=2;t.SceneFit.EvictGrown=1;
 for(i=0;i<12;++i) {
  TAKE(2,10,&s[i].Storage.Extents[0]);TAKE(7,1,&e);
  s[i].Context=&ctx;s[i].Cached=s[i].Reported=s[i].ReleaseRequested=1;s[i].CachedAt=i+1;
  s[i].Next=dwm.PrivateScenes;dwm.PrivateScenes=&s[i];
 }
 for(i=0;i<7;++i) TAKE(10+i,120,&e);
 TAKE(17,52,&e);
 AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f);assert(f.GlobalUnits==1024);
 /* No run of 20 comes of these scenes, and 90 units need more than eight. */
 assert(!AdmissionG3PrivateEvictPressure(&game,&view,20*U,FALSE,TRUE,&f));
 assert(!AdmissionG3PrivateEvictPressure(&game,&view,90*U,TRUE,TRUE,&f));
 for(i=0;i<12;++i) assert(!s[i].Released);
 /* A heap of 16 units needs two scenes: the oldest two. */
 while(!AppleAgxG3PrivateDecide(&t.PrivatePool,1,16) || f.GlobalUnits>1008) {
  assert(AdmissionG3PrivateEvictPressure(&game,&view,16*U,TRUE,TRUE,&f));++taken;
  AppleAgxG3PrivatePoolStats(&t.PrivatePool,1,&f);
 }
 assert(taken==2 && s[0].Released && s[1].Released && !s[2].Released);
 /* Eight a second at most. */
 for(i=0;i<12;++i) {f.GlobalUnits=1024;f.LargestFreeUnits=0;
  taken+=!!AdmissionG3PrivateEvictPressure(&game,&view,10*U,TRUE,TRUE,&f);}
 assert(taken==8 && !t.SceneFit.GrownRefused);
}
int main(void) {
 grown();in_the_way();heap_split();waiting();
 ADMISSION_G3_PROCESS p[6]={0}; ADMISSION_G3_PRIVATE_SCENE s[6]={0};
 CONTEXT ctx={0}; ADMISSION_BACKEND_MEMORY_VIEW view={0};
 APPLE_AGX_G3_PRIVATE_EXTENT fill[6]={0},wanted={0}; APPLE_AGX_G3_PRIVATE_POOL_STATS failure;
 st.Processes.Flink=&p[0].Link; st.Processes.Blink=&p[5].Link;
 for(unsigned i=0;i<6;i++) {
  p[i].State=&st; p[i].Graph.ProcessId=i+1; p[i].Graph.Created=1;p[i].Graph.RootIpa=0x10000u*(i+1);
  p[i].OsProcessId=100+i;
  p[i].Link.Flink=i==5?&st.Processes:&p[i+1].Link;
  p[i].Link.Blink=i?&p[i-1].Link:&st.Processes;
  if(i) {
   assert(AppleAgxG3PrivateAllocate(&st.PrivatePool,i+1,128*0x10000u,&fill[i]));
   assert(AppleAgxG3PrivateAllocate(&st.PrivatePool,i+1,(i==5?20:85)*0x10000u,&s[i].Storage.Extents[0]));
   s[i].Context=&ctx;s[i].Cached=s[i].Reported=s[i].ReleaseRequested=1;s[i].CachedAt=i;
   p[i].PrivateScenes=&s[i];
  }
 }
 /* 4*213+148=1000; requester24; real physical pool is exactly full. */
 assert(AppleAgxG3PrivateAllocate(&st.PrivatePool,1,24*0x10000u,&fill[0]));
 AppleAgxG3PrivatePoolStats(&st.PrivatePool,1,&failure);
 assert(failure.GlobalUnits==1024 && !failure.LargestFreeUnits && failure.OwnerUnits==24);
 assert(!AppleAgxG3PrivateAllocate(&st.PrivatePool,1,0x10000u,&wanted));
 p[1].Graph.JobInFlight=1;p[2].Graph.JobInFlight=1;p[3].Poisoned=1;s[4].Queued=1;
 /* Only owner6 is idle and safe; caller owns no cached scene. */
 assert(AdmissionG3PrivateEvictPressure(&p[0],&view,0x10000u,FALSE,FALSE,&failure));
 assert(s[5].Released && !s[1].Released && !s[2].Released && !s[3].Released && !s[4].Released);
 assert(AppleAgxG3PrivateAllocate(&st.PrivatePool,1,0x10000u,&wanted));
 assert(st.PrivatePressure[1]==1 && st.PrivatePressure[2]==100 && st.PrivatePressure[3]==105);
 /* No foreign eviction for quota refusal, even if other cache is safe. */
 p[1].Graph.JobInFlight=0; failure.OwnerUnits=APPLE_AGX_G3_PROCESS_UNITS;
 assert(!AdmissionG3PrivateEvictPressure(&p[0],&view,0x10000u,FALSE,FALSE,&failure));assert(!s[1].Released);
 failure.OwnerUnits=25;
 /* An allocator hard size refusal is not physical pressure. */
 assert(!AdmissionG3PrivateEvictPressure(&p[0],&view,9u<<20,FALSE,FALSE,&failure));assert(!s[1].Released);
 refuse_release=1;
 assert(!AdmissionG3PrivateEvictPressure(&p[0],&view,0x10000u,FALSE,FALSE,&failure));assert(!s[1].Released);
 refuse_release=0;p[1].Graph.Uncertain=1;
 assert(!AdmissionG3PrivateEvictPressure(&p[0],&view,0x10000u,FALSE,FALSE,&failure));
 /* Contiguous allocation requires more than the remaining19-unit run.
  * Reclaim one85-unit scene, then the32-unit request must succeed. */
 p[1].Graph.Uncertain=0;
 AppleAgxG3PrivatePoolStats(&st.PrivatePool,1,&failure);
 assert(failure.LargestFreeUnits==19 && !AppleAgxG3PrivateAllocate(&st.PrivatePool,1,32*0x10000u,&wanted));
 assert(AdmissionG3PrivateEvictPressure(&p[0],&view,32*0x10000u,FALSE,FALSE,&failure));
 assert(s[1].Released && AppleAgxG3PrivateAllocate(&st.PrivatePool,1,32*0x10000u,&wanted));
 /* Quarantine, submission and nonexistent graph cannot be reclaimed. */
 p[2].Graph.JobInFlight=0;s[2].Submitting=1;s[4].Queued=0;s[4].Quarantined=1;
 failure.LargestFreeUnits=0;
 assert(!AdmissionG3PrivateEvictPressure(&p[0],&view,0x10000u,FALSE,FALSE,&failure));
 s[2].Submitting=0;p[2].Graph.Created=0;
 assert(!AdmissionG3PrivateEvictPressure(&p[0],&view,0x10000u,FALSE,FALSE,&failure));
 puts("PASS");
}
'''

class GlobalPrivatePressure(unittest.TestCase):
    def test_full_pool_reclaims_foreign_cache_without_violating_owner_holds(self):
        text = SRC.read_text()
        funcs = '\n'.join([
            '#define ADMISSION_G3_PRIVATE_GROWN_EVICTIONS 8u',
            function(text, 'AdmissionG3PrivateEvictCached'),
            function(text, 'AdmissionG3PrivateIdleScene'),
            function(text, 'AdmissionG3PrivateSceneInRun'),
            function(text, 'AdmissionG3PrivateGrownVictim')])
        pressure = function(text, 'AdmissionG3PrivateEvictPressure')
        # Every try of the escape after its first is a retry.
        self.assertEqual(text.count('poolDeadline!=0ULL,&'), 3)
        if not pressure:
            pressure = '''static BOOLEAN AdmissionG3PrivateEvictPressure(ADMISSION_G3_PROCESS *p,
 ADMISSION_BACKEND_MEMORY_VIEW *v,UINT bytes,BOOLEAN split,BOOLEAN retry,const APPLE_AGX_G3_PRIVATE_POOL_STATS *s) {
 (void)bytes;(void)split;(void)retry;(void)s;return AdmissionG3PrivateEvictCached(p,v); }'''
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp)/'pressure.c'; exe = Path(tmp)/'pressure'
            source.write_text(PROGRAM.replace('@@FUNCTIONS@@', funcs+'\n'+pressure))
            build = subprocess.run([os.environ.get('CC','clang'),'-std=gnu11','-Wall','-Wextra','-Werror',
                '-fsanitize=address,undefined','-I',str(ROOT/'drivers/apple-agx/shared/include'),
                str(source),'-o',str(exe)],capture_output=True,text=True)
            self.assertEqual(build.returncode,0,build.stderr)
            run = subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
