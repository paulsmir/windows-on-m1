"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Wom1NativeReadyRuns proves an allocation per 16-KiB leaf instead of per 4-KiB
page. A submission may use only what the page loop would accept, so for every
kind of mismatch at every position both forms must return the same bytes, and a
sound extent must really take the short form. The switch is read live, and the
receipt has the layout its readers use.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

import test_g4_native_allocation_guard as guard
import test_g4_native_readiness_generation as generation
from g3_vidmm_replay import body

NAMES = ('AdmissionG3CopyPte', 'AdmissionG3NativeReadyRuns', 'AdmissionG3NativeReadyNote',
         'AdmissionGpuvaG3NativeQueryEscape')
STATE = 'ADMISSION_G3_PROCESS *Process; } ADMISSION_G3_STATE;'
STUBS = r'''
#define ADMISSION_G3_NATIVE_READY_RUNS 1
#define __prefetch __builtin_prefetch
typedef int BOOLEAN, LONG; typedef void VOID;
#define FALSE 0
typedef union { long long QuadPart; } LARGE_INTEGER;
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f) {
 static long long now; LARGE_INTEGER v; if (f) f->QuadPart=1000000; v.QuadPart=++now; return v; }
static LONG InterlockedCompareExchange(LONG *p, LONG v, LONG c) {
 LONG old=*p; if (old==c) *p=v; return old; }
'''


def with_runs(fixture, on):
    """The fixture's types with the switch, its receipt and the new form."""
    changes = (
        ('typedef unsigned UINT, ULONG;', STUBS + 'typedef unsigned UINT, ULONG;'),
        (STATE, '''ADMISSION_G3_PROCESS *Process; LONG NativeReadyRuns;
 struct { ULONGLONG Proofs, Pages, Ticks, TicksMax, NotReady; } NativeReadyStats[2];
 ULONGLONG NativeReadyFallback, NativeReadyDisagree; } ADMISSION_G3_STATE;'''))
    for old, new in changes:
        assert fixture.count(old) == 1, old
        fixture = fixture.replace(old, new)
    if on:
        old = 'state={0,&p}'
        assert fixture.count(old) == 1
        fixture = fixture.replace(old, 'state={0,&p,.NativeReadyRuns=1}')
    return fixture


CASES = r'''
/* An extent from 4 leaves before a 32-MiB boundary to 8 after it, so it crosses
 * two leaf tables; its first byte is 64-KiB aligned as the escape demands. */
#define PAGES 48u
#define ALLOC_VA 0x1101ff0000ULL
static APPLE_AGX_GPUVA_G3_NODE root,middle,table[2],re,me[2],leaves[16];
static APPLE_AGX_GPUVA_G3_NODE *rs[8],*ms[2048],*ls[2][2048];
static APPLE_AGX_GPUVA_G3_LOGICAL_PTE ptes[2][8192];
static ADMISSION_G3_PROCESS p;
static ADMISSION_G3_TABLE_SHADOW shadow[2];
static ADMISSION_ALLOCATION_HANDLE allocation;
static ADMISSION_CONTEXT a;
static ADMISSION_RENDER_CONTEXT c;
static ADMISSION_DEVICE d;
static ADMISSION_G3_STATE state;
static unsigned seed=1;
static unsigned rnd(void) { seed=seed*1103515245u+12345u; return seed>>8; }
#define PTE(i) (&ptes[((ALLOC_VA+(i)*4096ULL)>>25)&1][((ALLOC_VA+(i)*4096ULL)>>12)&8191])
#define LEAF(i) (&leaves[(i)/4u])
static void build(unsigned pool) {
 const ULONGLONG t[2]={0x920004000ULL,0x920008000ULL+((ULONGLONG)(rnd()&63)<<22)};
 memset(&p,0,sizeof(p));memset(ptes,0,sizeof(ptes));memset(ls,0,sizeof(ls));
 memset(ms,0,sizeof(ms));memset(rs,0,sizeof(rs));memset(leaves,0,sizeof(leaves));
 memset(shadow,0,sizeof(shadow));
 p.Contexts=&c;p.Graph.Created=1;p.Graph.RootTable=&root;root.Slots=rs;middle.Slots=ms;
 re.ChildTable=&middle;rs[(ALLOC_VA>>36)&7]=&re;
 for(unsigned k=0;k<2;++k) {
  table[k].Slots=ls[k];me[k].ChildTable=&table[k];me[k].AuxIpa=t[k];
  shadow[k].BrokerIpa=t[k];shadow[k].ResidentPtes=ptes[k];
  ADMISSION_G3_TABLE_SHADOW **b=&p.TableShadowBrokerBuckets[((t[k]>>14)^(t[k]>>22)^(t[k]>>30))&255];
  shadow[k].NextBroker=*b;*b=&shadow[k];
 }
 ms[(ALLOC_VA>>25)&2047]=&me[(ALLOC_VA>>25)&1];
 ms[((ALLOC_VA>>25)&2047)+1]=&me[((ALLOC_VA>>25)+1)&1];
 /* Sixteen pages beyond the extent belong to a neighbour. */
 for(unsigned i=0;i<PAGES+16;i+=4) {
  const ULONGLONG va=ALLOC_VA+i*4096ULL,ipa=0x900000000ULL+(((ULONGLONG)(rnd()&0xffff)*16+i/4)<<14);
  LEAF(i)->AuxIpa=ipa;LEAF(i)->Writable=1;ls[(va>>25)&1][(va>>14)&2047]=LEAF(i);
  for(unsigned j=0;j<4;++j) {
   APPLE_AGX_GPUVA_G3_LOGICAL_PTE *e=PTE(i+j);
   e->Flags=3;e->GuestIpa=e->NativeIpa=ipa+j*4096;e->SegmentId=pool ? 3u : rnd()%4;
   e->Allocation=i<PAGES ? (ULONG_PTR)&allocation : 77u;e->AllocationOffset=(i+j)*4096ULL;
  }
 }
}
#define KINDS 27u
/* Returns 0 when the kind has no meaning at this page. */
static int plant(unsigned kind,unsigned i) {
 const ULONGLONG va=ALLOC_VA+i*4096ULL;
 const unsigned k=(va>>25)&1,m=(va>>25)&2047,l=(va>>14)&2047;
 APPLE_AGX_GPUVA_G3_LOGICAL_PTE *e=PTE(i);
 switch(kind) {
 case 0: return 1;
 case 1: rs[(va>>36)&7]=NULL; return 1;
 case 2: re.ChildTable=NULL; return 1;
 case 3: middle.Slots=NULL; return 1;
 case 4: ms[m]=NULL; return 1;
 case 5: me[k].ChildTable=NULL; return 1;
 case 6: table[k].Slots=NULL; return 1;
 case 7: ls[k][l]=NULL; return 1;
 case 8: LEAF(i)->AuxIpa=0; return 1;
 case 9: LEAF(i)->AuxIpa+=16384; return 1;
 case 10: LEAF(i)->AuxIpa+=4096; return 1;
 case 11: LEAF(i)->Writable=0; return 1;
 case 12: e->Flags=2; return 1;
 case 13: e->Flags=1; return 1;
 case 14: e->Flags=0; return 1;
 case 15: ++e->Allocation; return 1;
 case 16: e->Allocation=0; return 1;
 case 17: e->AllocationOffset+=4096; return 1;
 case 18: e->SegmentId=e->SegmentId==3u ? 1u : 3u; return 1;
 case 19: e->NativeIpa=0; return 1;
 case 20: ++e->NativeIpa; return 1;
 case 21: e->GuestIpa+=4096; return 1;
 case 22: e->GuestIpa+=16384;e->NativeIpa+=16384; return 1;
 case 23: e->GuestIpa=e->NativeIpa=0; return 1;
 case 24: shadow[k].ResidentPtes=NULL; return 1;
 case 25: shadow[k].BrokerIpa+=0x4000; return 1;
 default: /* two pages of one leaf exchanged */
  if((i&3)==3) return 0;
  {ULONGLONG t=e->NativeIpa;e->NativeIpa=e->GuestIpa=e[1].NativeIpa;e[1].NativeIpa=e[1].GuestIpa=t;}
  return 1;
 }
}
static APPLE_AGX_G3_NATIVE_QUERY ask(unsigned on,APPLE_AGX_G3_NATIVE_QUERY q) {
 DXGKARG_ESCAPE e={&q,sizeof(q),{0},&p,&c,&d};
 memset(&p.NativeReady,0,sizeof(p.NativeReady));state.NativeReadyRuns=(LONG)on;
 assert(!AdmissionGpuvaG3NativeQueryEscape(&a,&e));assert(!refs && !locked);
 return q;
}
static unsigned ready,refused;
static void same(ULONGLONG bytes,unsigned write,unsigned pool) {
 APPLE_AGX_G3_NATIVE_QUERY q={0},off,on;
 ULONGLONG fallback=state.NativeReadyFallback;
 q.Magic=APPLE_AGX_G3_NATIVE_QUERY_MAGIC;q.Version=3;q.Bytes=sizeof(q);q.Allocation=42;
 q.GpuVa=ALLOC_VA;q.AllocationBytes=1;q.Write=write;q.Reserved=pool;
 allocation.Object.Description.Size=bytes;
 off=ask(0,q);on=ask(1,q);
 assert(!memcmp(&off,&on,sizeof(off)));
 assert(state.NativeReadyFallback-fallback==(off.Ready ? 0u : 1u) && !state.NativeReadyDisagree);
 if(off.Ready) {++ready;assert(off.Reserved2 && !off.Reason && !off.FailedVa);}
 else {++refused;assert(off.Reason && off.FailedVa>=ALLOC_VA && off.FailedVa<ALLOC_VA+bytes);}
}
int main(void) {
 unsigned rounds=0;
 state.Process=&p;a.Started=1;a.GpuvaG3State=&state;a.Interface.DxgkCbAcquireHandleData=acquire;
 a.Interface.DxgkCbReleaseHandleData=release;d.Object.Adapter=&a.ObjectAdapter;
 c.Object.Device=&d.Object;c.Win32Transport=1;
 allocation.Object.Magic=ADMISSION_ALLOCATION_OBJECT_MAGIC;
 opened.Magic=ADMISSION_OPEN_ALLOCATION_MAGIC;opened.RuntimeAllocation=42;
 opened.Device=&d;opened.Allocation=&allocation.Object;
 /* Every kind at every page, one page past the end included, for whole, short
  * and odd extents, read and write, any segment and pool only. */
 static const ULONGLONG sizes[]={PAGES*4096ULL,PAGES*4096ULL-1,PAGES*4096ULL-3*4096,
  16*4096ULL,16*4096ULL+1,17*4096ULL+5,4096ULL,1ULL};
 for(unsigned kind=0;kind<KINDS;++kind) for(unsigned i=0;i<=PAGES;++i)
  for(unsigned s=0;s<sizeof(sizes)/sizeof(sizes[0]);++s) for(unsigned mode=0;mode<4;++mode) {
   build(mode>>1);
   if(!plant(kind,i)) continue;
   const unsigned before=refused;
   same(sizes[s],mode&1,mode>>1);
   /* Nothing planted, or only behind the extent's last leaf: ready. */
   if(!kind || (kind>6 && kind<24 && i/4u>(sizes[s]-1)/16384u)) assert(refused==before);
   /* A foreign page inside the extent is refused by both forms. */
   if(kind==15 && i*4096ULL<sizes[s]) assert(refused==before+1);
   ++rounds;
   middle.Slots=ms;
  }
 /* Several faults at once: the first one decides, as page by page. */
 for(unsigned n=0;n<20000;++n) {
  const unsigned pool=rnd()&1,faults=rnd()%4;
  build(pool);
  for(unsigned f=0;f<faults;++f) (void)plant(rnd()%KINDS,rnd()%PAGES);
  same(1+rnd()%(PAGES*4096u),rnd()&1,pool);
  ++rounds;middle.Slots=ms;
 }
 /* The accounting: proofs only, never a cache hit. */
 {
  APPLE_AGX_G3_NATIVE_QUERY q={0};DXGKARG_ESCAPE e={&q,sizeof(q),{0},&p,&c,&d};
  build(0);allocation.Object.Description.Size=PAGES*4096ULL-1;
  memset(state.NativeReadyStats,0,sizeof(state.NativeReadyStats));state.NativeReadyRuns=1;
  q.Magic=APPLE_AGX_G3_NATIVE_QUERY_MAGIC;q.Version=3;q.Bytes=sizeof(q);q.Allocation=42;
  q.GpuVa=ALLOC_VA;q.AllocationBytes=4096;q.Write=1;
  for(unsigned i=0;i<3;++i) {q.Ready=0;assert(!AdmissionGpuvaG3NativeQueryEscape(&a,&e) && q.Ready==1);}
  assert(state.NativeReadyStats[1].Proofs==1 && state.NativeReadyStats[1].Pages==PAGES);
  assert(state.NativeReadyStats[1].Ticks && state.NativeReadyStats[1].TicksMax==state.NativeReadyStats[1].Ticks);
  assert(!state.NativeReadyStats[1].NotReady && !state.NativeReadyStats[0].Proofs);
  /* Off again is off for the very next proof. */
  state.NativeReadyRuns=0;q.Ready=0;q.Reserved2=0;
  assert(!AdmissionGpuvaG3NativeQueryEscape(&a,&e) && q.Ready==1 && state.NativeReadyStats[0].Proofs==1);
 }
 assert(ready>1000 && refused>1000);
 printf("%u comparisons, %u ready, %u refused\n",rounds,ready,refused);
 return 0;
}
'''

SWITCH = r"""
#include <assert.h>
#include <string.h>
#include <wchar.h>
typedef unsigned ULONG, UINT; typedef unsigned long long ULONGLONG;
typedef unsigned char UCHAR; typedef int BOOLEAN, LONG; typedef void *HANDLE; typedef void VOID;
typedef union {long long QuadPart;} LARGE_INTEGER;
typedef struct {const wchar_t *text;} UNICODE_STRING; typedef const wchar_t *PCWSTR;
typedef struct {ULONG TitleIndex,Type,DataLength;UCHAR Data[1];}
    KEY_VALUE_PARTIAL_INFORMATION,*PKEY_VALUE_PARTIAL_INFORMATION;
typedef struct {void *PhysicalDeviceObject;} ADMISSION_CONTEXT;
typedef struct { int Lock; LONG NativeReadyRuns;
  struct { ULONGLONG Proofs, Pages, Ticks, TicksMax, NotReady; } NativeReadyStats[2];
  ULONGLONG NativeReadyFallback, NativeReadyDisagree; } ADMISSION_G3_STATE;
#define TRUE 1
#define FALSE 0
#define PLUGPLAY_REGKEY_DEVICE 1
#define KEY_QUERY_VALUE 1
#define KeyValuePartialInformation 2
#define REG_DWORD 4
#define REG_BINARY 3
#define NT_SUCCESS(s) ((s)>=0)
static ULONG value,type=REG_DWORD,length=4; static int query,busy,locked,opened,closed,writes;
static ULONGLONG out[15];
static int IoOpenDeviceRegistryKey(void *p,int k,int a,HANDLE *h) {
  assert(k==1 && a==1 && !locked); *h=p; ++opened; return 0;}
static void RtlInitUnicodeString(UNICODE_STRING *s,const wchar_t *t) {s->text=t;}
static int ZwQueryValueKey(HANDLE k,UNICODE_STRING *n,int w,
    PKEY_VALUE_PARTIAL_INFORMATION v,ULONG cap,ULONG *bytes) {
  assert(k && w==2 && cap>=16 && !wcscmp(n->text,L"Wom1NativeReadyRuns"));
  v->Type=type;v->DataLength=length;memcpy(v->Data,&value,4);*bytes=16;return query;}
static void ZwClose(HANDLE k) {assert(k);++closed;}
static int ZwSetValueKey(HANDLE k,UNICODE_STRING *n,ULONG t,ULONG kind,void *p,ULONG bytes) {
  assert(k && !t && kind==REG_BINARY && !locked && bytes==sizeof(out) &&
         !wcscmp(n->text,L"Wom1NativeReadyReceipt"));
  memcpy(out,p,bytes);++writes;return 0;}
static LONG InterlockedExchange(LONG *p,LONG v) {LONG o=*p;*p=v;return o;}
static LARGE_INTEGER KeQueryPerformanceCounter(LARGE_INTEGER *f) {
  LARGE_INTEGER v={0};f->QuadPart=24000000;return v;}
static BOOLEAN ExTryToAcquireFastMutex(int *l) {(void)l;if(busy)return FALSE;locked=1;return TRUE;}
static void ExReleaseFastMutex(int *l) {(void)l;assert(locked);locked=0;}
@@CODE@@
int main(void) {
  int device; ADMISSION_CONTEXT c={&device}; ADMISSION_G3_STATE s; unsigned i;
  memset(&s,0,sizeof(s));
  for (i=0;i<2;++i) {
    s.NativeReadyStats[i].Proofs=10+i;s.NativeReadyStats[i].Pages=20+i;
    s.NativeReadyStats[i].Ticks=24u*(30+i);s.NativeReadyStats[i].TicksMax=24u*(40+i);
    s.NativeReadyStats[i].NotReady=50+i;
  }
  s.NativeReadyFallback=60;s.NativeReadyDisagree=61;
  /* Without a valid value the default counts: the value is its opposite, so a
   * value taken in spite of its form shows. */
  value=!DEFAULT;
  query=-1; AdmissionG3NativeReadyExport(&c,&s,&device); assert(s.NativeReadyRuns==DEFAULT && out[2]==DEFAULT);
  query=0; value=1; AdmissionG3NativeReadyExport(&c,&s,&device);
  assert(s.NativeReadyRuns==1 && out[0]==1 && out[1]==120 && out[2]==1);
  for (i=0;i<10;++i) assert(out[3+i]==10*(i%5+1)+i/5);
  assert(out[13]==60 && out[14]==61);
  /* A busy lock costs the receipt, not the switch. */
  value=0; busy=1; AdmissionG3NativeReadyExport(&c,&s,&device);
  assert(!s.NativeReadyRuns && writes==2);
  busy=0; value=!DEFAULT; length=2; AdmissionG3NativeReadyExport(&c,&s,&device); assert(s.NativeReadyRuns==DEFAULT);
  length=4; type=3; AdmissionG3NativeReadyExport(&c,&s,&device); assert(s.NativeReadyRuns==DEFAULT);
  type=REG_DWORD; AdmissionG3NativeReadyExport(&c,&s,&device); assert(s.NativeReadyRuns==!DEFAULT);
  c.PhysicalDeviceObject=0; AdmissionG3NativeReadyExport(&c,&s,&device); assert(s.NativeReadyRuns==DEFAULT);
  assert(opened==closed && opened==6 && writes==6);
  return 0;
}
"""


class NativeReadyRuns(unittest.TestCase):
    def functions(self, *more):
        source = guard.KMD.read_text(encoding='latin1')
        return '\n'.join(body(source, n) for n in NAMES + more)

    def test_both_forms_answer_alike_for_every_mismatch_and_position(self):
        fixture = guard.KMD_FIXTURE[:guard.KMD_FIXTURE.index('static APPLE_AGX_GPUVA_G3_NODE root')]
        fixture = '#include <stdio.h>\n' + with_runs(fixture, False)
        guard.NativeAllocationGuard().compile_run(
            fixture.replace('@@FUNCS@@', self.functions()) + CASES, graph=True)

    def test_page_graph_cases_hold_with_the_switch_on(self):
        """The hand-written graph cases of the page loop, answered by the new form."""
        guard.NativeAllocationGuard().compile_run(
            with_runs(guard.KMD_FIXTURE, True).replace('@@FUNCS@@', self.functions()), graph=True)

    def test_real_graph_mutations_invalidate_and_reprove_with_the_switch_on(self):
        """Leaf remaps, downgrades, root moves and table reuse through the real
        graph: the new form refuses and recovers exactly where the loop does."""
        class Case(generation.NativeReadinessMutation):
            def fixture(self):
                text = super().fixture()
                helpers = '\n'.join(body(guard.KMD.read_text(encoding='latin1'), n) for n in NAMES[1:3])
                old = 'NTSTATUS AdmissionGpuvaG3NativeQueryEscape('
                assert text.count(old) == 1
                return with_runs(text.replace(old, helpers + '\n' + old), False)
        original = guard.NativeAllocationGuard.compile_run

        def switched(test, source, **options):
            old = 'state={0,&p}'
            self.assertEqual(source.count(old), 1)
            source = source.replace(old, 'state={0,&p,.NativeReadyRuns=1}')
            # The page loop's visit counts do not apply; its answers do.
            source = re.sub(r'walks==\d+', '(walks+1u>0u)', source)
            return original(test, source.replace('AppleAgxGpuvaG3GraphDestroy(&p.Graph)',
                'state.NativeReadyStats[1].Proofs && state.NativeReadyFallback && '
                '!state.NativeReadyDisagree && AppleAgxGpuvaG3GraphDestroy(&p.Graph)'), **options)
        guard.NativeAllocationGuard.compile_run = switched
        try:
            Case('test_real_graph_leaf_topology_and_reuse_invalidate_before_reproof'
                 ).test_real_graph_leaf_topology_and_reuse_invalidate_before_reproof()
        finally:
            guard.NativeAllocationGuard.compile_run = original

    def test_switch_is_read_live_and_reported(self):
        """0 is off, another number on; absent, mistyped, of a wrong length or
        without a device object it is the default the source declares (off in a
        source without one). A change counts from the next receipt export in
        both directions."""
        source = guard.KMD.read_text(encoding='latin1')
        defaults = dict(re.findall(r'^#define (ADMISSION_\w+_DEFAULT) (TRUE|FALSE)$', source, re.M))
        declared = 'BOOLEAN Default)' in body(source, 'AdmissionPagingSwitchOn')
        self.assertEqual(len(defaults), 5 if declared else 0)
        macros = ''.join(f'#define {n} {v}\n' for n, v in defaults.items())
        macros += f"#define DEFAULT {defaults['ADMISSION_NATIVE_READY_RUNS_DEFAULT'] if declared else 'FALSE'}\n"
        code = '\n'.join(body(source, n) for n in (
            'AdmissionPagingSwitchOn', 'AdmissionNativeReadyRunsOn',
            'AdmissionG3NativeReadyExport'))
        with tempfile.TemporaryDirectory(prefix='ready-runs-switch-') as tmp:
            src, exe = Path(tmp) / 'case.c', Path(tmp) / 'case'
            src.write_text(SWITCH.replace('@@CODE@@', macros + code))
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                           check=True, timeout=60)
            subprocess.run([str(exe)], check=True, timeout=30)
        export = body(source, 'AdmissionGpuvaG3BrokerRunExport')
        self.assertLess(export.index('AdmissionG3NativeReadyExport(adapter, state, key);'),
                        export.index('ExTryToAcquireFastMutex'))


if __name__ == '__main__':
    unittest.main()
