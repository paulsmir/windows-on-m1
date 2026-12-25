"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Wom1NativeProofKeep keeps the readiness proofs when a page table is linked into
an empty slot. A kept proof that a full walk would refuse lets a submission use
an unmapped, foreign or read-only page, so after every step of a random history
on the real graph each proof in force must agree with a full walk, and every
query must answer as with the switch off.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import test_g4_native_allocation_guard as guard
import test_g4_native_readiness_generation as generation
import test_g4_native_ready_runs as runs
from g3_vidmm_replay import body

CASES = r'''
#define ROOTS 2u
#define MIDDLES 2u
#define LEAVES 5u
#define ALLOCS 10u
#define TABLE(k) (0x10000000ULL+(k)*0x4000ULL) /* roots, middles, leaf tables */
#define ROOT(k) TABLE(k)
#define MIDDLE(k) TABLE(ROOTS+(k))
#define LEAF(k) TABLE(ROOTS+MIDDLES+(k))
static ADMISSION_G3_PROCESS p;
static APPLE_AGX_GPUVA_G3_REGISTRY registry;
static APPLE_AGX_G3_NATIVE_CACHE_STATS stats;
static ADMISSION_G3_TABLE_SHADOW shadow[LEAVES];
static APPLE_AGX_GPUVA_G3_LOGICAL_PTE ptes[LEAVES][8192];
static struct {ADMISSION_ALLOCATION_HANDLE h;ULONGLONG va,bytes,token[2],ipa;} al[ALLOCS];
static ADMISSION_CONTEXT a;static ADMISSION_RENDER_CONTEXT c;static ADMISSION_DEVICE d;
static ADMISSION_G3_STATE state;
static struct fixture f;
static unsigned seed;
static unsigned rnd(unsigned n) {seed=seed*1103515245u+12345u;return (seed>>8)%n;}
static ULONGLONG trace;
static void note(ULONGLONG v) {trace=(trace^v)*0x100000001b3ULL;}
static unsigned long long proofs_checked,ranges_checked;
/* The page loop's own acceptance, from the graph and the shadows alone. */
static int walk(ULONGLONG allocation,ULONGLONG va,ULONGLONG bytes,unsigned access) {
 ULONGLONG ipa;
 if(!AppleAgxGpuvaG3GraphInspectRangeAccess(&p.Graph,va,(UINT)bytes,access&1u,NULL)) return 0;
 for(ULONGLONG o=0;o<bytes;o+=4096) {
  const APPLE_AGX_GPUVA_G3_LOGICAL_PTE *e=AdmissionG3CopyPte(&p,va+o);
  if(!e || !(e->Flags&1) || ((access&1u) && !(e->Flags&2)) || e->Allocation!=allocation ||
     e->AllocationOffset!=o || !e->NativeIpa || e->NativeIpa!=e->GuestIpa ||
     !AppleAgxGpuvaG3GraphTranslateVa(&p.Graph,va+o,&ipa) || ipa!=e->NativeIpa) return 0;
 }
 return 1;
}
static void every_proof_holds(void) {
 ULONGLONG live=0;
 if(p.Graph.Uncertain) return; /* every query is refused before the cache */
 for(unsigned b=0;b<APPLE_AGX_G3_NATIVE_CACHE_BUCKETS;++b) for(unsigned w=0;w<4;++w) {
  const APPLE_AGX_G3_NATIVE_PROOF *e=&p.NativeReady.Entries[b][w];
  if(!e->Token || e->Token<=p.NativeReady.InvalidBefore) continue;
  ++live;++proofs_checked;assert(walk(e->Allocation,e->Va,e->Bytes,e->Access));
 }
 assert(live==p.NativeReady.Live);
 for(unsigned i=0;i<APPLE_AGX_GPUVA_G3_PROOF_ENTRIES;++i) {
  const APPLE_AGX_GPUVA_G3_RANGE_PROOF *r=&p.Graph.Proofs[i];
  if(!r->Valid) continue;
  ++ranges_checked;
  assert(AppleAgxGpuvaG3GraphInspectRangeAccess(&p.Graph,r->Va,r->Bytes,r->Write,NULL));
 }
}
static void prove(unsigned i,unsigned write,int with_token) {
 APPLE_AGX_G3_NATIVE_QUERY q={0};DXGKARG_ESCAPE e={&q,sizeof(q),{0},&p,&c,&d};
 q.Magic=APPLE_AGX_G3_NATIVE_QUERY_MAGIC;q.Version=3;q.Bytes=sizeof(q);q.Allocation=42;
 q.GpuVa=al[i].va;q.AllocationBytes=al[i].bytes;q.Write=write;
 q.Reserved2=with_token ? al[i].token[write] : 0;
 opened.Allocation=&al[i].h.Object;
 note((ULONGLONG)(unsigned)AdmissionGpuvaG3NativeQueryEscape(&a,&e));assert(!refs && !locked);
 note(q.Ready);note(q.Reason);note(q.FailedVa);
 if(!p.Graph.Uncertain) {
  assert(q.Ready==(unsigned)walk((ULONG_PTR)&al[i].h,al[i].va,al[i].bytes,write));
  if(q.Ready) al[i].token[write]=q.Reserved2;
  note(AppleAgxGpuvaG3GraphContainsRangeAccessCached(&p.Graph,al[i].va,(UINT)al[i].bytes,write));
 }
}
/* As UpdatePageTable: the graph first, then the logical entries. */
static void map_leaf(unsigned i,unsigned k,ULONGLONG ipa,unsigned write) {
 const ULONGLONG va=al[i].va+k*16384ULL;const unsigned n=(unsigned)(va>>14)&2047;
 ULONGLONG table;unsigned t;
 if(!AppleAgxGpuvaG3GraphLeafTableIpa(&p.Graph,va,&table)) return;
 for(t=0;t<LEAVES && LEAF(t)!=table;++t) {}
 assert(t<LEAVES);
 if(!AppleAgxGpuvaG3GraphUpdateLeaf(&p.Graph,table,n,ipa,write)) return;
 AdmissionG3NativeInvalidatePtes(&p,ptes[t],n*4u,4u);
 for(unsigned j=0;j<4;++j) {
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *e=&ptes[t][n*4+j];
  memset(e,0,sizeof(*e));
  if(!ipa) continue;
  e->Flags=1u|(write ? 2u : 0u);e->GuestIpa=e->NativeIpa=ipa+j*4096;
  e->Allocation=(ULONG_PTR)&al[i].h;e->AllocationOffset=k*16384ULL+j*4096;
 }
 AdmissionG3NativeInvalidatePtes(&p,ptes[t],n*4u,4u);
}
static void map_all(unsigned i,unsigned write) {
 for(unsigned k=0;k<al[i].bytes/16384;++k) map_leaf(i,k,al[i].ipa+k*16384ULL,write);
}
static void link_table(ULONGLONG parent,unsigned index,ULONGLONG child) {
 note(AppleAgxGpuvaG3GraphUpdateParent(&p.Graph,parent,index,child));
}
static void reset_leaf(unsigned t) {
 AdmissionG3NativeInvalidatePtes(&p,ptes[t],0u,8192u);memset(ptes[t],0,sizeof(ptes[t]));
}
/* A slot below the extents (filled before) or one of the many empty ones. */
static unsigned window(void) {return rnd(8) ? 4u+rnd(500) : rnd(4);}
static void step(void) {
 const unsigned i=rnd(ALLOCS),op=rnd(200);
 if(op<90) prove(i,rnd(4)!=0,1);
 else if(op<95) prove(i,rnd(2),0);
 else if(op<120) {map_all(i,rnd(8)!=0);prove(i,1,1);}
 else if(op<123) map_leaf(i,rnd((unsigned)(al[i].bytes/16384)),0,0);
 else if(op<127) {const unsigned k=rnd((unsigned)(al[i].bytes/16384));
  map_leaf(i,k,al[i].ipa+k*16384ULL,rnd(2));}
 else if(op<129) {al[i].ipa=0x40000000ULL+((ULONGLONG)rnd(0x4000)<<18);map_all(i,1);}
 else if(op<165) link_table(MIDDLE(rnd(MIDDLES)),window(),LEAF(rnd(LEAVES))); /* fill or replace */
 else if(op<168) link_table(MIDDLE(rnd(MIDDLES)),rnd(4),0);
 else if(op<175) link_table(ROOT(rnd(ROOTS)),rnd(8),MIDDLE(rnd(MIDDLES)));
 else if(op<176) link_table(ROOT(rnd(ROOTS)),rnd(8),0);
 else if(op<178) note(AppleAgxGpuvaG3GraphBindRoot(&p.Graph,ROOT(rnd(ROOTS))));
 else if(op<180) { /* a table page used at another level, then as a leaf table again */
  const unsigned t=rnd(LEAVES);
  const bool ok=AppleAgxGpuvaG3GraphRegisterTable(&p.Graph,LEAF(t),1u);
  note(ok);
  if(ok) {reset_leaf(t);assert(AppleAgxGpuvaG3GraphRegisterTable(&p.Graph,LEAF(t),2u));}
 } else if(op<196) { /* additive link beside a running job */
  p.Graph.LiveAdditive=1;p.Graph.JobInFlight=1;
  link_table(MIDDLE(rnd(MIDDLES)),window(),LEAF(rnd(LEAVES)));
  p.Graph.LiveAdditive=0;p.Graph.JobInFlight=0;
 } else if(op<198) { /* a leaf withdrawn in the graph alone, before its logical entries */
  const ULONGLONG va=al[i].va+rnd((unsigned)(al[i].bytes/16384))*16384ULL;ULONGLONG table;
  if(AppleAgxGpuvaG3GraphLeafTableIpa(&p.Graph,va,&table))
   note(AppleAgxGpuvaG3GraphUpdateLeaf(&p.Graph,table,(unsigned)(va>>14)&2047,0,false));
 } else { /* the broker refuses the link */
  refuse=3u;link_table(MIDDLE(rnd(MIDDLES)),window(),LEAF(rnd(LEAVES)));refuse=0u;
 }
}
static ULONGLONG history(unsigned start,unsigned steps,unsigned keep) {
 static APPLE_AGX_GPUVA_V5_CLIENT client;
 APPLE_AGX_GPUVA_V5_IO io={&f,write64,read64,write32,barrier,0};
 memset(&p,0,sizeof(p));memset(&registry,0,sizeof(registry));memset(ptes,0,sizeof(ptes));
 memset(shadow,0,sizeof(shadow));memset(&f,0,sizeof(f));f.bulk=1;
 memset(al,0,sizeof(al));
 seed=start;trace=0;
 assert(AppleAgxGpuvaV5ClientInit(&client,&io));
 assert(AppleAgxGpuvaG3GraphInit(&p.Graph,&client,1,1,allocate,free_node,0));
 p.Contexts=&c;p.Graph.InvalidateNative=AdmissionG3NativeInvalidate;p.Graph.InvalidateContext=&p;
 p.Graph.Registry=&registry;registry.KeepProofsAtLink=keep;p.NativeReady.Stats=&stats;
 assert(AppleAgxGpuvaG3GraphCreate(&p.Graph,ROOT(0),false));
 for(unsigned k=1;k<ROOTS;++k) assert(AppleAgxGpuvaG3GraphRegisterTable(&p.Graph,ROOT(k),0));
 for(unsigned k=0;k<MIDDLES;++k) assert(AppleAgxGpuvaG3GraphRegisterTable(&p.Graph,MIDDLE(k),1));
 for(unsigned t=0;t<LEAVES;++t) {
  const ULONGLONG ti=LEAF(t);ADMISSION_G3_TABLE_SHADOW **b=
   &p.TableShadowBrokerBuckets[((ti>>14)^(ti>>22)^(ti>>30))&255];
  assert(AppleAgxGpuvaG3GraphRegisterTable(&p.Graph,ti,2));
  shadow[t].BrokerIpa=ti;shadow[t].ResidentPtes=ptes[t];shadow[t].NextBroker=*b;*b=&shadow[t];
 }
 /* Two root slots of four 32-MiB windows; every second extent crosses into
  * the next window. */
 for(unsigned i=0;i<ALLOCS;++i) {
  const ULONGLONG window=((ULONGLONG)(i&1)<<36)+((ULONGLONG)(i/2%4)<<25);
  al[i].h.Object.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;
  al[i].bytes=(i%3==0 ? 96u : 8u)*16384ULL;
  al[i].va=window+(i&2 ? (1ULL<<25)-4*16384 : 0x100000ULL*(i+1));
  al[i].h.Object.Description.Size=al[i].bytes;
  al[i].ipa=0x40000000ULL+((ULONGLONG)i<<24);
 }
 link_table(ROOT(0),0,MIDDLE(0));link_table(ROOT(0),1,MIDDLE(1));
 for(unsigned k=0;k<8;++k) link_table(MIDDLE(k/4),k%4,LEAF(k%LEAVES));
 for(unsigned s=0;s<steps && !p.Graph.Uncertain;++s) {
  step();
  every_proof_holds();
 }
 p.Graph.Uncertain=0;assert(AppleAgxGpuvaG3GraphDestroy(&p.Graph));
 return trace;
}
static APPLE_AGX_G3_NATIVE_CACHE_STATS total,offs;
int main(void) {
 a.Started=1;a.GpuvaG3State=&state;state.Process=&p;a.Interface.DxgkCbAcquireHandleData=acquire;
 a.Interface.DxgkCbReleaseHandleData=release;d.Object.Adapter=&a.ObjectAdapter;
 c.Object.Device=&d.Object;c.Win32Transport=1;opened.Magic=ADMISSION_OPEN_ALLOCATION_MAGIC;
 opened.RuntimeAllocation=42;opened.Device=&d;
 (void)AdmissionGpuvaG3NativeQueryBatchEscape;
 for(unsigned n=1;n<=60;++n) {
  APPLE_AGX_G3_NATIVE_CACHE_STATS off;ULONGLONG t;
  memset(&stats,0,sizeof(stats));t=history(n,400,0);off=stats;
  assert(!off.Topology[6] && !off.Checks);
  memset(&stats,0,sizeof(stats));assert(history(n,400,1)==t);
  /* Every other event is the same one and drops as before. */
  assert(!stats.Topology[0] && stats.Topology[6]+stats.Topology[5]==off.Topology[0]);
  for(unsigned r=1;r<5;++r) assert(stats.Topology[r]==off.Topology[r]);
  assert(stats.Hits+stats.Checks>=off.Hits && !stats.ChecksFailed);
  total.Hits+=stats.Hits;total.MissesStale+=stats.MissesStale;total.Checks+=stats.Checks;
  for(unsigned r=0;r<7;++r) {total.Topology[r]+=stats.Topology[r];total.TopologyProofs[r]+=stats.TopologyProofs[r];}
  offs.Hits+=off.Hits;offs.MissesStale+=off.MissesStale;
 }
 /* The histories must reach every kind of event with proofs in force. */
 for(unsigned r=1;r<7;++r) assert(total.Topology[r] && total.TopologyProofs[r]);
 printf("%llu proofs and %llu ranges walked again; hits %llu -> %llu, dropped %llu -> %llu; "
        "links kept %llu with %llu proofs; checks %llu\n",proofs_checked,ranges_checked,
        offs.Hits,total.Hits,offs.MissesStale,total.MissesStale,total.Topology[6],
        total.TopologyProofs[6],total.Checks);
 assert(total.Checks && total.Hits>offs.Hits && total.MissesStale<offs.MissesStale);
 return 0;
}
'''


class NativeProofKeep(unittest.TestCase):
    def test_every_kept_proof_agrees_with_a_full_walk(self):
        fixture = generation.NativeReadinessMutation().fixture()
        fixture = fixture.replace('#include <assert.h>',
                                  '#include <assert.h>\n#include <stdio.h>\n#include <stdlib.h>')
        text = (guard.ROOT / 'tests/apple_agx_gpuva_g3_graph_test.c').read_text()
        broker = text[text.index('struct fixture {'):text.index('static unsigned long long update_visits;')]
        broker = broker.replace('static void release(', 'static void free_node(')
        old = '  f->response.Epoch = 7u;\n'
        self.assertEqual(broker.count(old), 1)
        broker = 'static unsigned refuse;\n' + broker.replace(
            old, old + '  f->response.Status = refuse;\n')
        guard.NativeAllocationGuard().compile_run(fixture + broker + CASES, graph=True)

    def test_switch_is_read_live_and_reported(self):
        """Absent, 0 or mistyped is off; a change counts from the next receipt
        export in both directions; the receipt has the layout its readers use."""
        source = guard.KMD.read_text(encoding='latin1')
        code = '\n'.join(body(source, n) for n in (
            'AdmissionPagingSwitchOn', 'AdmissionG3NativeProofExport'))
        head, tail = runs.SWITCH.split('@@CODE@@')
        start = head.index('typedef struct { int Lock; LONG NativeReadyRuns;')
        end = head.index('} ADMISSION_G3_STATE;')
        head = ('#include "apple_agx_g3_native_cache.h"\n' + head[:start] +
                'typedef struct { int Lock; struct { unsigned KeepProofsAtLink; } Registry;\n'
                '  APPLE_AGX_G3_NATIVE_CACHE_STATS NativeCacheStats; ' + head[end:])
        for old, new in (('Wom1NativeReadyRuns', 'Wom1NativeProofKeep'),
                         ('Wom1NativeReadyReceipt', 'Wom1NativeProofReceipt'),
                         ('out[15]', 'out[23]')):
            self.assertEqual(head.count(old), 1)
            head = head.replace(old, new)
        head = head.replace('static LONG InterlockedExchange(LONG *p',
                            'static LONG InterlockedExchange(volatile LONG *p')
        case = r'''
int main(void) {
  int device; ADMISSION_CONTEXT c={&device}; ADMISSION_G3_STATE s; unsigned i;
  APPLE_AGX_G3_NATIVE_CACHE_STATS *n=&s.NativeCacheStats;
  memset(&s,0,sizeof(s));(void)KeQueryPerformanceCounter;
  n->Hits=103;n->MissesNew=104;n->MissesStale=105;
  for(i=0;i<7;++i) {n->Topology[i]=106+2*i;n->TopologyProofs[i]=107+2*i;}
  n->MappingDrops=120;n->Checks=121;n->ChecksFailed=122;
  #define EXPORT(on) do {AdmissionG3NativeProofExport(&c,&s,&device); \
    assert(s.Registry.KeepProofsAtLink==(on));} while(0)
  query=-1;EXPORT(0);assert(!out[2]);
  query=0;value=1;EXPORT(1);
  assert(out[0]==1 && out[1]==sizeof(out) && out[2]==1);
  for(i=3;i<23;++i) assert(out[i]==100+i);
  value=0;busy=1;EXPORT(0);assert(writes==2);
  busy=0;value=1;length=2;EXPORT(0);
  length=4;type=3;EXPORT(0);
  type=REG_DWORD;EXPORT(1);
  c.PhysicalDeviceObject=0;EXPORT(0);
  assert(opened==closed && opened==6 && writes==6);
  return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='proof-keep-switch-') as tmp:
            src, exe = Path(tmp) / 'case.c', Path(tmp) / 'case'
            src.write_text(head + code + case)
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', '-I', str(guard.SHARED / 'include'),
                            str(src), '-o', str(exe)], check=True, timeout=60)
            subprocess.run([str(exe)], check=True, timeout=30)
        export = body(source, 'AdmissionGpuvaG3BrokerRunExport')
        self.assertLess(export.index('AdmissionG3NativeProofExport(adapter, state, key);'),
                        export.index('ExTryToAcquireFastMutex'))


if __name__ == '__main__':
    unittest.main()
