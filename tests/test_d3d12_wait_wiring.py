"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Diagnostic instrumentation must preserve the runtime CPU-map branch contract.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_d3d12_wait_profile import ROOT

class WaitWiring(unittest.TestCase):
    def test_private_staging_does_not_call_runtime_lock(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        A timer inserted after an unbraced else must not make LockCb unconditional.
        Compile/replay the actual private-staging branch under the x86 C++ mode.
        """
        s=(ROOT/'drivers/apple-agx/render-admission/umd/src/umd_win32_screen.c').read_text()
        start=s.index('#ifdef APPLE_AGX_GPUVA_WINSYS\n#ifdef APPLE_AGX_NATIVE_STAGING\n    if (nativeAddress)')
        end=s.index('    {\n      UINT values[2]',start)
        code='''
#include <cassert>
#include "agx_win32_wait.h"
#define S_OK 0
#define TRUE 1
#define FAILED(h) ((h)<0)
#define E_FAIL -1
#define SUCCEEDED(h) ((h)>=0)
typedef int BOOL;
#include "umd_lock2.h"
static unsigned calls,starts,ends,records,Token=1,allocation=5,buffer;
static bool standing; /* the record exists before the call enters the kernel */
unsigned AdmissionUmdWaitBegin(unsigned){++starts;return 1;}
void AdmissionUmdWaitEnd(unsigned){++ends;}
extern "C" {
long long AdmissionUmdSlowWaitBegin(void){return 0;}
void AdmissionUmdSlowWaitEnd(void *,unsigned,unsigned,unsigned long long,long long){}
int AdmissionUmdWaitOutside(void *,int){return 0;}
void AdmissionUmdLockBegin(AgxUmdLockRecord *,const void *,const void *,unsigned site,unsigned a,unsigned flags){
 assert(site==AgxWaitLock && a==5 && flags==16 && !standing);standing=true;}
void AdmissionUmdLockEnd(AgxUmdLockRecord *,const void *,long hr){assert(standing && hr==7);standing=false;++records;}
}
struct Lock {void *pData;struct {unsigned Value;} Flags;};
static int cb(void *,Lock *p){assert(standing);++calls;p->pData=(void *)22;return 7;}
struct Callbacks {int (*pfnLockCb)(void *,Lock *);};
struct Device {Callbacks *KernelCallbacks;struct {void *handle;}RuntimeDevice;};
static bool AdmissionUmdScreenLock2(Device *,unsigned *,unsigned,Lock *){assert(!"the switch is off");return false;}
static bool AdmissionUmdScreenLock2Shared(Device *,unsigned *,unsigned,unsigned long long,Lock *){return false;} /* its own buffer */
static int AdmissionUmdGpuvaWaitLastUse(Device *,unsigned long long){assert(!"nothing deferred");return 0;}
static void test(void *privateStaging){
 bool lock2=false;int lockWay=ADMISSION_UMD_LOCK2_WAY_OLD;unsigned long long lastUse=9;Lock lock={};lock.Flags.Value=16;int result=-1;Callbacks callbacks{cb};Device d{&callbacks,{}};Device *device=&d;unsigned *buffer=&::buffer;
'''+s[start:end]+'''
 if(privateStaging){assert(result==0 && lock.pData==privateStaging);}
 else{assert(result==7 && lock.pData==(void*)22);}
}
int main(){test((void*)11);assert(!calls && !starts && !ends && !records);
 test(nullptr);assert(calls==1 && starts==1 && ends==1 && records==1 && !standing);}
'''
        with tempfile.TemporaryDirectory() as d:
            src=Path(d)/'map.cpp';src.write_text(code);exe=Path(d)/'map'
            run=subprocess.run(['clang++','-std=c++17','-DAPPLE_AGX_GPUVA_WINSYS',
                '-I'+str(ROOT/'drivers/apple-agx/mesa/winsys'),
                '-I'+str(ROOT/'drivers/apple-agx/render-admission/umd/include'),str(src),'-o',str(exe)],capture_output=True,text=True)
            self.assertEqual(run.returncode,0,run.stderr)
            run=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(run.returncode,0,run.stderr)


if __name__=='__main__': unittest.main()
