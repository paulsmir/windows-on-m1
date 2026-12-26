"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

The Windows winsys returns allocation failure while retaining unused BO cache
storage, unlike Asahi's pressure recovery, and gave up while its own
submissions still held memory: one refused buffer of a replay removed the
device (EXP3286 o3309). Compile its real allocation transaction and cache
functions: reclaim idle cache entries first, then wait for the oldest own
submission at a time, else sleep, because Windows may free a destroyed
allocation later; all of it bounded in attempts and time, never after a
backend fault, and only an idle entry is ever destroyed.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_g4_bo_cache import BODY, HDR, SRC, function


STUBS = r'''
static int64_t now, slow, slow_first, slept, ends; static int retires, stuck, reported; static unsigned report[5];
static int64_t os_time_get_nano(void) { return now; }
static void os_time_sleep(int64_t us) { slept+=us; now+=us*1000; }
/* the fence wait of the runtime has no timeout: a submission still running is never retired here */
static int AgxWin32GpuvaComplete(AGX_WIN32_GPUVA_SPACE *s, uint64_t fence) { (void)s; (void)fence; return !stuck && now>=ends; }
static void AgxWin32AsahiDrainPendingVa(AGX_WIN32_ASAHI_BACKEND *b) { (void)b; }
static int AgxWin32GpuvaRetire(AGX_WIN32_GPUVA_SPACE *s, uint64_t fence) {
  assert(AgxWin32GpuvaComplete(s,fence));
  ++retires;
  if(s->OlderCount) { assert(fence==s->Older[0].Fence); memmove(s->Older,s->Older+1,--s->OlderCount*sizeof(s->Older[0])); }
  else { assert(s->Held && fence==s->RenderFence); s->Held=NULL; s->HeldCount=0; s->RenderFence=0; }
  return 1;
}
static int AgxWin32GpuvaFenceHeld(const AGX_WIN32_GPUVA_SPACE *s, uint64_t fence) {
  return (s->Held && s->RenderFence==fence) || (s->OlderCount && s->Older[0].Fence==fence); }
static void (*AgxWin32CreateOutsideHook)(int);
static void bind_refused(AGX_WIN32_ASAHI_BACKEND *b,struct windows_bo *bo) { (void)b; free(bo); }
static void pressure_hook(unsigned a,unsigned b,unsigned c,unsigned d,unsigned e) {
  ++reported; report[0]=a; report[1]=b; report[2]=c; report[3]=d; report[4]=e; }
static void (*AgxWin32BoPressureHook)(unsigned,unsigned,unsigned,unsigned,unsigned)=pressure_hook;
@@KINDS@@
static unsigned kinds[2*AgxWin32KindCount], kinds_seen; static int kinds_disposed;
static void kinds_hook(const unsigned *v) { ++kinds_seen; kinds_disposed=disposed; memcpy(kinds,v,sizeof(kinds)); }
static void (*AgxWin32BoKindsHook)(const unsigned *)=kinds_hook;
'''


class BoPressure(unittest.TestCase):
    def test_allocation_pressure_reclaims_waits_and_ends(self):
        text = SRC.read_text()
        # Exact production creation transaction, before publishing Base/VA/owner.
        start = text.index('  {\n  AGX_WIN32_NATIVE_DEVICE_RESULT created=')
        end = text.index('  bo->Base.dev=native;', start)
        transaction = text[start:end]
        prefix = BODY[:BODY.index('@@FUNCS@@')]
        prefix = prefix.replace('int Failed, Closing;',
                                'int Failed, Closing, Buffers; int64_t CreateShortUntil; unsigned LiveBos, RefusalKinds; void *UnpublishedBo;'
                                ' void **HandleMap; APPLE_AGX_U32 HandleMapCap; void *CodeSpares[16]; unsigned CodeSpareCount, CodeSpareWanted, CodeSpareStats[5]; struct agx_bo *CodeSpareUnmapped; int64_t CodeSpareUntil;')
        prefix = prefix.replace('unsigned OlderCount; } AGX_WIN32_GPUVA_SPACE;',
                                'unsigned OlderCount; uint64_t RenderFence; int Terminal; } AGX_WIN32_GPUVA_SPACE;')
        prefix = prefix.replace('unsigned ClassId; } Buffer; APPLE_AGX_U64 ConstructionSerial; } Backing;',
                                'unsigned ClassId; } Buffer; APPLE_AGX_U64 ConstructionSerial; int Live; } Backing;')
        prefix = prefix.replace('static int disposed, refuse;',
                                'static int disposed, refuse, fail_dispose;')
        prefix = prefix.replace('(void)bo; if(refuse) return 0;',
                                'if(fail_dispose) bo->Backend->Failed=1; if(refuse) return 0;')
        prefix = prefix.replace('unsigned flags; int refcnt; };',
                                'unsigned flags; int refcnt; const char *label; };\n#define AGX_BO_EXEC 4u')
        prefix = prefix.replace('int Imported, Cached,', 'struct windows_bo *NextUnpublished; int Spare, Imported, Cached,')
        limits = '\n'.join(l for l in HDR.read_text().splitlines()
                           if l.startswith(('#define AGX_WIN32_BO_CACHE_', '#define AGX_WIN32_PRESSURE_', '#define AGX_WIN32_CREATE_')))
        prefix = prefix.replace('@@LIMITS@@', limits)
        funcs = '\n'.join(function(text, n) for n in (
            'cache_storage_bytes', 'cache_in_flight', 'cache_evict_oldest', 'cache_put', 'cache_take',
            'cache_flush', 'cache_reclaim'))
        funcs += '\n' + '\n'.join(function(text, n) for n in ('keep_unpublished', 'create_sleep', 'bo_kind', 'refusal_kinds', 'code_spares_drop', 'create_reclaim', 'create_retry'))
        header = HDR.read_text()
        kinds = header[header.index('#define AGX_WIN32_REFUSAL_KINDS'):header.index('/* values: {KiB, KiB of those')]
        kinds += header[header.index('#define AGX_WIN32_CODE_SPARES_MAX'):header.index('struct agx_device;')]
        program = prefix + STUBS.replace('@@KINDS@@', kinds) + funcs + r'''
#define APPLE_AGX_GPUVA_WINSYS 1
#define AGX_WIN32_ASAHI_FAIL(b, site) ((b)->Failed = (int)(site))
static void (*AgxWin32BatchRefusalHook)(unsigned,unsigned,unsigned,unsigned);
typedef enum { AgxWin32NativeDeviceSuccess, AgxWin32NativeDeviceArgument,
  AgxWin32NativeDeviceState, AgxWin32NativeDeviceRange, AgxWin32NativeDeviceStale,
  AgxWin32NativeDeviceCallback } AGX_WIN32_NATIVE_DEVICE_RESULT;
static int calls, retained, fail_again, late, spare;
static AGX_WIN32_NATIVE_DEVICE_RESULT first;
static AGX_WIN32_NATIVE_DEVICE_RESULT AgxWin32NativeDeviceCreateBo(
    int *device, unsigned cls, size_t bytes, unsigned align, unsigned access,
    void *backing) {
  (void)device; (void)backing;
  assert(cls==1 && bytes==0x730000 && align==0x10000 && access==0x2c);
  ++calls;
  now+=calls==1 ? slow_first : slow;
  if(calls==1 || fail_again || calls<late) return first;
  assert(disposed>0 || late); /* Capacity comes from actual destruction, not uncache. */
  return AgxWin32NativeDeviceSuccess;
}
static struct windows_bo *attempt(AGX_WIN32_ASAHI_BACKEND *b) {
  const unsigned cls=1, align=0x10000, access=0x2c;
  const size_t bytes=0x730000;
  const int64_t timed_start=now; (void)timed_start;
  struct windows_bo *bo=calloc(1,sizeof(*bo));
  assert(bo); bo->Backend=b; bo->Backing.Live=retained; bo->Spare=spare;
@@TRANSACTION@@
  return bo;
}
static struct windows_bo entries[4];
static void setup(AGX_WIN32_ASAHI_BACKEND *b, unsigned count) {
  memset(b,0,sizeof(*b)); memset(entries,0,sizeof(entries));
  calls=disposed=refuse=fail_dispose=retained=fail_again=late=0;
  now=1; slow=slow_first=slept=0; ends=0; retires=0; stuck=0; reported=0;
  first=AgxWin32NativeDeviceCallback;
  for(unsigned i=0;i<count;++i) {
    entries[i].Backend=b; entries[i].Base.size=0x100000;
    entries[i].Gpuva.Bound=1; entries[i].Gpuva.Allocation=10+i;
    entries[i].Backing.Buffer.ClassId=1;
    assert(cache_put(&entries[i]));
  }
}
int main(void) {
  AGX_WIN32_ASAHI_BACKEND b;
  /* Clean allocation failure with idle resources: release before retry. */
  setup(&b,2);
  struct windows_bo *newbo=attempt(&b);
  assert(newbo && calls==2 && disposed==2 && !b.CacheCount && !b.CacheBytes);
  assert(!b.Failed && !b.UnpublishedBo); free(newbo);
  /* Ordinary success keeps reuse, and exact cache hits allocate nothing. */
  setup(&b,2); first=AgxWin32NativeDeviceSuccess;
  newbo=attempt(&b); assert(newbo && calls==1 && !disposed && b.CacheCount==2); free(newbo);
  assert(cache_take(&b,0x100000,0,1)==&entries[1] && calls==1 && !disposed);
  /* Current + older submissions retain their entries and release order. */
  setup(&b,4); uint64_t current=10, older=12;
  b.Gpuva.Held=&current; b.Gpuva.HeldCount=1;
  b.Gpuva.Older[0].Handles=&older; b.Gpuva.Older[0].Count=1; b.Gpuva.OlderCount=1;
  newbo=attempt(&b); assert(newbo && calls==2 && disposed==2); free(newbo);
  assert(b.CacheCount==2 && b.CacheBytes==0x200000);
  assert(b.Cache[0]==&entries[0] && b.Cache[1]==&entries[2]);
  assert(entries[0].Cached && entries[2].Cached);
  assert(!entries[1].Cached && !entries[3].Cached);
  assert(!retires); /* idle memory was enough: no submission is waited for */
  /* All busy: the oldest own submission first, one at a time, the newest last. */
  setup(&b,3); current=10; older=12; uint64_t middle=99;
  b.Gpuva.Held=&current; b.Gpuva.HeldCount=1; b.Gpuva.RenderFence=7;
  b.Gpuva.Older[0]=(AGX_WIN32_GPUVA_SET){&middle,1,5}; b.Gpuva.Older[1]=(AGX_WIN32_GPUVA_SET){&older,1,6}; b.Gpuva.OlderCount=2;
  uint64_t third=11; b.Gpuva.Older[0].Handles=&third;
  newbo=attempt(&b); assert(newbo && calls==2 && retires==1 && disposed==1 && !entries[1].Cached); free(newbo);
  assert(b.CacheCount==2 && b.Gpuva.OlderCount==1 && b.Gpuva.Held && !slept);
  assert(reported==1 && report[0]==1 && report[1]==1 && report[4]==1);
  setup(&b,1); b.Gpuva.Held=&current; b.Gpuva.HeldCount=1; b.Gpuva.RenderFence=7;
  newbo=attempt(&b); assert(newbo && calls==2 && retires==1 && disposed==1); free(newbo);
  /* The receipt: every BO once, by kind, idle apart, before the cache is emptied; four times and no more. */
  setup(&b,1);
  { struct windows_bo live[9]; memset(live,0,sizeof(live)); void *map[16]={0};
    static const struct { const char *label; unsigned flags,kib; } rows[9]={{"GPU indirect USC",0,64},{"GPU indirect VDM",0,128},
      {"Upload ring",0,256},{"Descriptor heap",0,512},{"Texture",AGX_BO_EXEC,1024},{"Index buffer",0,2048},
      {"Render target",0,4096},{"Batch pool",0,8192},{NULL,0,16384}};
    for(unsigned i=0;i<9;++i) { live[i].Backend=&b; live[i].Base.label=rows[i].label; live[i].Base.flags=rows[i].flags;
      live[i].Base.size=(size_t)rows[i].kib<<10; live[i].Gpuva.Allocation=100+i; map[1+i]=&live[i]; }
    entries[0].Base.label="Texture"; map[12]=&entries[0]; b.HandleMap=map; b.HandleMapCap=16;
    struct windows_bo range=live[5]; range.Virtual=1; map[14]=&range;
    uint64_t busy=101; b.Gpuva.Held=&busy; b.Gpuva.HeldCount=1; b.Gpuva.RenderFence=7; stuck=1;
    kinds_seen=0; newbo=attempt(&b); assert(newbo && kinds_seen==1 && !kinds_disposed); free(newbo);
    static const unsigned want[]={1024,1024, 192,64, 256,256, 512,512, 1024,1024, 2048,2048, 4096,4096, 24576,24576};
    assert(!memcmp(kinds,want,sizeof(want)));
    for(unsigned i=0;i<6;++i) { calls=0; b.HandleMapCap=0; assert((newbo=attempt(&b))); free(newbo); }
    assert(kinds_seen==4); }
  /* Spare shader packs go first and are enough; none is made for a while. */
  setup(&b,1); b.Gpuva.Held=&current; b.Gpuva.HeldCount=1; b.Gpuva.RenderFence=7; stuck=1;
  { struct windows_bo packs[2]; memset(packs,0,sizeof(packs)); b.CodeSpareWanted=8;
    for(unsigned i=0;i<2;++i) { packs[i].Backend=&b; packs[i].Base.refcnt=1; b.CodeSpares[b.CodeSpareCount++]=&packs[i].Base; }
    newbo=attempt(&b); assert(newbo && calls==2 && disposed==2 && !b.CodeSpareCount && b.CacheCount==1 && !slept); free(newbo);
    assert(!packs[0].Base.refcnt && b.CodeSpareUntil>=now+4900000000ll && b.CodeSpareStats[AgxWin32CodeSpareDropped]==2); }
  /* A refused spare is not worth anything: no retry, no wait, no receipt, the cache and the next creation as before. */
  setup(&b,2); spare=1; { const unsigned seen=kinds_seen; assert(!attempt(&b) && calls==1 && !disposed && b.CacheCount==2);
    assert(!slept && !reported && kinds_seen==seen && !b.CreateShortUntil && !b.Failed); } spare=0;
  /* A submission that does not end: bounded, the entry stays, a clean refusal. */
  setup(&b,1); b.Gpuva.Held=&current; b.Gpuva.HeldCount=1; b.Gpuva.RenderFence=7; stuck=fail_again=1;
  assert(!attempt(&b) && !disposed && b.CacheCount==1 && !b.Failed && !retires && calls>1);
  assert(now<=AGX_WIN32_CREATE_RETRY_NS+70000000ll);
  /* The refusals after it, within seconds, cost a frame or two each: a list of them must not add up to a hang. */
  { const int64_t from=now; calls=0; assert(!attempt(&b) && calls>1 && now-from<=AGX_WIN32_CREATE_RETRY_SHORT_NS+70000000ll);
    now+=AGX_WIN32_CREATE_SHORT_WINDOW_NS; const int64_t again=now; calls=0;
    assert(!attempt(&b) && now-again>AGX_WIN32_CREATE_RETRY_SHORT_NS+70000000ll); }
  /* The kernel waited two seconds before it refused: idle memory and own submissions are still tried after it. */
  setup(&b,2); slow_first=2000000000ll;
  newbo=attempt(&b); assert(newbo && calls==2 && disposed==2 && !b.Failed); free(newbo);
  setup(&b,1); b.Gpuva.Held=&current; b.Gpuva.HeldCount=1; b.Gpuva.RenderFence=7; slow_first=2000000000ll; ends=2030000000ll;
  newbo=attempt(&b); assert(newbo && calls==2 && retires==1 && disposed==1 && now>=ends && now<ends+3000000); free(newbo);
  /* Windows frees what was destroyed only later: a later attempt gets it. */
  setup(&b,1); late=4;
  newbo=attempt(&b); assert(newbo && calls==4 && disposed==1 && slept==4000+8000 && !b.Failed); free(newbo);
  /* A kernel that takes long to refuse again ends it: the time runs from the first refusal. */
  setup(&b,0); fail_again=1; slow_first=2000000000ll; slow=400000000ll;
  assert(!attempt(&b) && calls==3 && !b.Failed);
  /* Refused dispose leaves refcnt-zero BO collectible, but destroys nothing. */
  setup(&b,2); refuse=1; fail_again=1;
  assert(!attempt(&b) && !disposed && !b.CacheCount && !b.CacheBytes);
  assert(!entries[0].Cached && !entries[0].Base.refcnt && !b.Failed);
  /* Persistent shortage remains a clean, bounded refusal. */
  setup(&b,2); fail_again=1;
  assert(!attempt(&b) && calls==1+(int)AGX_WIN32_PRESSURE_ATTEMPTS && disposed==2 && !b.Failed && !b.UnpublishedBo);
  assert(slept==(2000<<AGX_WIN32_PRESSURE_ATTEMPTS)-2000-2000 && reported==1 && !report[4]);
  /* No cache, invalid/state/range/stale results: don't discard unrelated BOs. */
  setup(&b,0); fail_again=1; assert(!attempt(&b) && !disposed);
  for(first=AgxWin32NativeDeviceArgument; first<AgxWin32NativeDeviceCallback; ++first) {
    AGX_WIN32_NATIVE_DEVICE_RESULT result=first;
    setup(&b,2); first=result;
    assert(!attempt(&b) && calls==1 && !disposed && b.CacheCount==2 && !b.Failed);
  }
  /* Uncertain rollback must keep the failed BO and terminate as before. */
  setup(&b,2); retained=1;
  assert(!attempt(&b) && calls==1 && !disposed && b.CacheCount==2);
  assert(b.Failed && b.UnpublishedBo); free(b.UnpublishedBo);
  /* Backend fails while disposing: even released bytes don't authorize retry. */
  setup(&b,2); fail_dispose=1;
  assert(!attempt(&b) && calls==1 && b.Failed);
  /* Preexisting closing/failed state doesn't run a pressure sweep. */
  setup(&b,2); b.Closing=1;
  assert(!attempt(&b) && calls==1 && !disposed && b.CacheCount==2);
  setup(&b,2); b.Failed=1;
  assert(!attempt(&b) && calls==1 && !disposed && b.CacheCount==2);
  puts("BO allocation pressure: PASS");
}
'''.replace('@@TRANSACTION@@', transaction)
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp)/'pressure.c', Path(tmp)/'pressure'
            src.write_text(program)
            built = subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra',
                '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                str(src), '-o', str(exe)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout+built.stderr)
            ran = subprocess.run([str(exe)], text=True, capture_output=True)
            self.assertEqual(ran.returncode, 0, ran.stdout+ran.stderr)
            self.assertIn('BO allocation pressure: PASS', ran.stdout)


if __name__ == '__main__':
    unittest.main()
