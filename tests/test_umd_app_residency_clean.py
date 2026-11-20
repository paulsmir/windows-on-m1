"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
OOM note A2(a) (architect D7, 2026-11-19): the recoverable residency point is
the application's own MakeResident, which must fail with E_OUTOFMEMORY cleanly,
nothing half-resident. Today the D3D12 MakeResident DDI is a no-op (resources
are resident for their lifetime), so the clean-failure building block a B1
MakeResident would use is the UMD residency path: under a fake VidMm that
refuses every round (the idle sibling trimmed, then CantTrimFurther, then the
hard refusal with NumAllocations 0), make_resident of three slots
- sends all three in ONE MakeResidentCb per round (no per-object partial calls),
- returns 0 with none of the three Resident, their copy holds and submission
  holds released and the device NOT terminal (it stays usable),
- leaves a held sibling untouched and only drops an idle sibling's reference.
Partial acceptance (NumAllocations < count) stays terminal on the submission
path by design (test_umd_partial_residency); an application MakeResident under
B1 must instead evict the accepted subset - a B1 design item, not tested here.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_umd_persistent_residency import BODY, ROOT, SRC, function


class AppResidencyClean(unittest.TestCase):
    def test_total_refusal_is_clean_and_atomic(self):
        funcs = '\n'.join(function(SRC.read_text(), n) for n in (
            'watch_slots', 'find_slot', 'release_copies', 'allocation_handle', 'translate_handles',
            'trim_residency_with', 'trim_residency', 'residency_request', 'make_resident'))
        code = BODY[:BODY.index('@@FUNCS@@')] + funcs + r'''
static unsigned rounds, overbudget, per_call_bad;
static HRESULT refuse(HANDLE,D3DDDI_MAKERESIDENT*r){
 ++rounds; if(r->NumAllocations!=3) ++per_call_bad;
 if(r->Flags.CantTrimFurther) ++overbudget;
 r->NumBytesToTrim=64u<<20; r->NumAllocations=0; return E_OUTOFMEMORY;
}
int main(){
 unsetenv("APPLE_AGX_UMD_CANT_TRIM_FURTHER");
 CB cb={refuse,ev};ADMISSION_UMD_DEVICE d={};d.Magic=ADMISSION_UMD_DEVICE_MAGIC;
 d.PagingQueue=(HANDLE)1;d.KernelCallbacks=&cb;
 for(unsigned i=0;i<3;++i){auto &s=d.ScreenBuffers[i];s.Active=1;s.Token=10+i;s.KernelAllocation=0x100+i;
  s.StagingAllocation=0x200+i;s.CanonicalGpuVa=0x10000*(i+1);s.Bytes=65536;}
 auto &held=d.ScreenBuffers[3];held.Active=held.Resident=1;held.SubmissionHolds=1;held.KernelAllocation=0x103;held.Bytes=65536;held.Token=13;
 auto &idle=d.ScreenBuffers[4];idle.Active=idle.Resident=1;idle.KernelAllocation=0x104;idle.Token=14;idle.Bytes=65536;
 uint64_t tokens[]={10,11,12},fence=0;
 assert(make_resident(&d,tokens,3,&fence)==0);
 assert(per_call_bad==0 && rounds>=2 && overbudget==1);
 for(unsigned i=0;i<3;++i){auto &s=d.ScreenBuffers[i];assert(!s.Resident && !s.CopyHeld && s.SubmissionHolds==0);}
 assert(!d.DrawTerminal && fence==0 && d.GpuvaFailure==E_OUTOFMEMORY);
 assert(held.Resident && held.SubmissionHolds==1);
 assert(!idle.Resident && evicted==1);
 puts("app residency clean: PASS");
}
'''
        with tempfile.TemporaryDirectory() as td:
            p = Path(td); (p / 'test.cpp').write_text(code)
            z = subprocess.run(['clang++', '-std=c++17', '-include', str(ROOT / 'tests/d3d12_wait_disabled_fixture.h'),
                                '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                                '-I' + str(ROOT / 'drivers/apple-agx/render-admission/umd/include'),
                                str(p / 'test.cpp'), '-o', str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(z.returncode, 0, z.stderr)
            z = subprocess.run([str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(z.returncode, 0, z.stderr)
            self.assertIn('app residency clean: PASS', z.stdout)


if __name__ == '__main__':
    unittest.main()
