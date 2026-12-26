"""Executable RC45 whole-held-set readiness transport regressions."""
import unittest

import test_g4_native_allocation_guard as guard
from test_g4_mesa_pool_residency_replay import body


class NativeQueryBatch(unittest.TestCase):
    def test_batch_preserves_all_native_identity_and_extent_guards(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? Batching must not
        authorize an omitted interior page, foreign allocation, stale native
        address, short caller prefix, wrong context, or a read-only write.
        """
        source = guard.KMD.read_text()
        self.assertTrue('AdmissionGpuvaG3NativeQueryBatchEscape(' in source,
                      'per-BO escape transport has no whole-held-set batch')
        funcs = '\n'.join(body(source, n) for n in (
            'AdmissionG3CopyPte', 'AdmissionGpuvaG3NativeQueryEscape',
            'AdmissionGpuvaG3NativeQueryBatchEscape'))
        wrapper = r'''
static NTSTATUS batch_one(ADMISSION_CONTEXT *a, DXGKARG_ESCAPE *e) {
 struct { APPLE_AGX_G3_NATIVE_QUERY_BATCH Header; APPLE_AGX_G3_NATIVE_QUERY Entries[1]; } b = {0};
 DXGKARG_ESCAPE request = *e;
 b.Header.Magic=APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAGIC;
 b.Header.Version=APPLE_AGX_G3_NATIVE_QUERY_BATCH_VERSION;
 b.Header.Bytes=sizeof(b);b.Header.Count=1;
 memcpy(b.Entries,e->pPrivateDriverData,sizeof(b.Entries));
 request.pPrivateDriverData=&b;
 request.PrivateDriverDataSize=e->PrivateDriverDataSize==sizeof(b.Entries) ? sizeof(b) : sizeof(b)-1;
 NTSTATUS status=AdmissionGpuvaG3NativeQueryBatchEscape(a,&request);
 memcpy(e->pPrivateDriverData,b.Entries,sizeof(b.Entries));
 if (!status) assert(b.Header.Ready==b.Entries[0].Ready);
 return status;
}
'''
        fixture = guard.KMD_FIXTURE.replace('@@FUNCS@@', funcs + wrapper)
        # Reuse the independently hand-constructed real page graph cases,
        # routing each through the production batch dispatcher as well.
        fixture = fixture.replace('assert(AdmissionGpuvaG3NativeQueryEscape(&a,&e)',
                                  'assert(batch_one(&a,&e)')
        guard.NativeAllocationGuard().compile_run(fixture, graph=True)

    def test_batch_wire_bounds_and_all_or_nothing_readiness(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A valid first
        allocation must not hide a later bad one, malformed envelope, missing
        entry, stale output, or failed runtime-handle authentication.
        """
        source = guard.KMD.read_text()
        self.assertTrue('AdmissionGpuvaG3NativeQueryBatchEscape(' in source)
        funcs = '\n'.join(body(source, n) for n in (
            'AdmissionG3CopyPte', 'AdmissionGpuvaG3NativeQueryEscape',
            'AdmissionGpuvaG3NativeQueryBatchEscape'))
        fixture = guard.KMD_FIXTURE.replace('@@FUNCS@@', funcs)
        start = fixture.index(' #define CHECK')
        fixture = fixture[:start] + r'''
 struct { APPLE_AGX_G3_NATIVE_QUERY_BATCH Header; APPLE_AGX_G3_NATIVE_QUERY Entries[2]; } b;
 DXGKARG_ESCAPE request=e;request.pPrivateDriverData=&b;request.PrivateDriverDataSize=sizeof(b);
 #define INIT() do {memset(&b,0,sizeof(b));b.Header.Magic=APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAGIC; \
 b.Header.Version=APPLE_AGX_G3_NATIVE_QUERY_BATCH_VERSION;b.Header.Bytes=sizeof(b);b.Header.Count=2; \
 b.Entries[0]=q;b.Entries[1]=q;} while(0)
 #define RUN() AdmissionGpuvaG3NativeQueryBatchEscape(&a,&request)
 #define BAD(change) do {INIT();change;assert(RUN()!=0);assert(!b.Header.Ready && !refs && !locked);} while(0)
 INIT();assert(sizeof(b.Header)==32);assert(RUN()==0 && b.Header.Ready==1 && !refs && !locked);
 BAD(b.Header.Magic++);BAD(b.Header.Version=3);BAD(b.Header.Bytes--);
 BAD(b.Header.Count=0);BAD(b.Header.Count=1);BAD(b.Header.Count=3);
 BAD(b.Header.Count=APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAX+1u);
 BAD(b.Header.Count=0xffffffffu);BAD(b.Header.FailedIndex=1);
 BAD(b.Header.Reserved[0]=1);BAD(b.Header.Reserved[1]=1);
 INIT();b.Header.Ready=1;assert(RUN()!=0);
 BAD(b.Entries[1].Ready=1);BAD(b.Entries[1].Reserved2=1);
 BAD(b.Entries[1].Allocation=43);
 BAD(request.PrivateDriverDataSize=sizeof(b)-1);request.PrivateDriverDataSize=sizeof(b);
 BAD(request.PrivateDriverDataSize=sizeof(b)+1);request.PrivateDriverDataSize=sizeof(b);
 INIT();b.Entries[1].GpuVa+=65536;
 assert(RUN()==0 && !b.Header.Ready && b.Header.FailedIndex==1);
 assert(b.Entries[0].Ready && !b.Entries[1].Ready && b.Entries[1].FailedVa);
 INIT();b.Entries[0].GpuVa+=65536;
 assert(RUN()==0 && !b.Header.Ready && !b.Header.FailedIndex);
 assert(!b.Entries[0].Ready && !b.Entries[1].Ready && !refs && !locked);
 // A resubmission must use zeroed outputs, never a previous Ready result.
 INIT();assert(RUN()==0 && b.Header.Ready);assert(RUN()!=0);
}
'''
        guard.NativeAllocationGuard().compile_run(fixture, graph=True)


    def test_umd_proves_a_set_larger_than_one_escape_in_parts(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? More than
        BATCH_MAX held buffers refused the submission, which ends the device.
        In parts: no entry may be left out or proved in place of another, a
        failure in a later part must name its own slot, and an earlier ready
        part alone must never authorize the submission.
        """
        from test_umd_async_render_completion import function
        fixture = guard.UMD_FIXTURE[:guard.UMD_FIXTURE.index('int main() {')]
        for old, new in (
                ('ADMISSION_UMD_SCREEN_BUFFER,4>', 'ADMISSION_UMD_SCREEN_BUFFER,10001>'),
                ('SCREEN_BUFFER_SCAN(d) 4u', 'SCREEN_BUFFER_SCAN(d) 10001u'),
                (' && q->Allocation!=4', ''),
                ('b->Count==2 && ', 'b->Count && b->Count<=APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAX && '),
                ('  q->Ready=q->Allocation!=bad;', """
  assert(q->GpuVa==0x10000ull*q->Allocation);
  assert(e->PrivateDriverDataSize>=(size_t)((char *)(q+1)-(char *)b));
  ++seen[q->Allocation];q->Reserved2=100u+q->Allocation;
  if(q->Allocation==read_only && q->Write) {q->Reason=APPLE_AGX_G3_NATIVE_QUERY_READ_ONLY;b->FailedIndex=i;return S_OK;}
  q->Ready=q->Allocation!=bad;"""),
                ('static HRESULT escape_cb(', 'static unsigned seen[10003], read_only;\nstatic HRESULT escape_cb(')):
            self.assertEqual(fixture.count(old), 1, old)
            fixture = fixture.replace(old, new)
        fixture += r"""
static ADMISSION_UMD_DEVICE d;
static void run(unsigned count) {
 memset(seen,0,sizeof(seen));escapes=queries=touches=0;
 for(unsigned i=1;i<10001;++i) {auto &s=d.ScreenBuffers[i];s={};s.Active=s.CopyHeld=i<=count;
  s.KernelAllocation=i+1;s.CanonicalGpuVa=0x10000ull*(i+1);s.Bytes=65536;s.SubmissionHolds=1;s.Flags=8;}
}
static void proved(unsigned count,unsigned times) {
 for(unsigned i=1;i<=count;++i) assert(seen[i+1]==times && d.ScreenBuffers[i].NativeReadyToken==101u+i);
 for(unsigned i=count+1;i<10001;++i) assert(!seen[i+1] && !d.ScreenBuffers[i].NativeReadyToken);
}
int main() {
 (void)submit;(void)hold;
 CALLBACKS cbks={cb,signal_cb,escape_cb};ADAPTER a={ADMISSION_UMD_ADAPTER_MAGIC,{9}};
 d.Adapter=&a;d.KernelCallbacks=&cbks;d.KernelContext=7;d.RuntimeDevice.handle=3;d.RenderSyncObject=8;uploads=1;
 const unsigned max=APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAX;bad=0;
 for(unsigned n: {max-1,max,max+1,2*max,2*max+1,10000u}) {
  run(n);assert(native_held_ready(&d,0x10000) && escapes==(n+max-1)/max);proved(n,1);
 }
 // every held slot needs an entry: the list and its indices share one block
 {run(10000);auto &s=d.ScreenBuffers[0];s=d.ScreenBuffers[1];s.KernelAllocation=10002;s.CanonicalGpuVa=0x10000ull*10002;
  assert(native_held_ready(&d,0x10000) && escapes==3 && s.NativeReadyToken==10102u);
  for(unsigned i=1;i<=10000;++i) assert(d.ScreenBuffers[i].NativeReadyToken==101u+i);
  s={};}
 // the last part has one buffer that is not backed
 run(2*max+1);bad=2*max+2;assert(!native_held_ready(&d,0x10000) && touches==1 && escapes==6);
 for(unsigned i=1;i<=2*max+1;++i) assert(!d.ScreenBuffers[i].NativeReadyToken);
 // a deferred page in the second part: one touch, then the whole set again
 run(10000);bad=max+500;deferred=true;assert(native_held_ready(&d,0x10000) && touches==1 && escapes==5);deferred=false;
 for(unsigned i=1;i<=10000;++i) assert(seen[i+1]==(i+1<=max+500 ? 2u : 1u));
 // a read-only view in the third part loses its own write flag, no other's
 bad=0;read_only=2*max+100;run(10000);assert(native_held_ready(&d,0x10000) && escapes==6 && !touches);
 for(unsigned i=1;i<=10000;++i) assert(d.ScreenBuffers[i].Flags==(i+1==read_only ? 0u : 8u));
 assert(!allocations && !locks && !submits);
}
"""
        funcs = '\n'.join(function(guard.UMD.read_text(), n) for n in ('native_held_ready', 'submit'))
        guard.NativeAllocationGuard().compile_run(fixture.replace('@@FUNCS@@', funcs), cpp=True)


if __name__ == '__main__':
    unittest.main()
