"""A busy kernel must cost time or one picture, never the device (EXP3276).

After a GPU reset every CPU copy was refused with STATUS_DEVICE_BUSY. User mode
saw a plain E_FAIL, replaced or failed the allocation and marked the whole
backend failed: Explorer lost its device 11 times. The production functions run
here against a kernel that answers busy a given number of times.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/apple-agx'
SRC = DRIVER / 'render-admission/umd/src/umd_gpuva_windows.c'


def function(text, name):
    m = re.search(r'(?m)^static (?:int|UINT|void|const BYTE \*)\s*' + name + r'\([^;{]*\)\s*\{', text)
    if not m:
        raise AssertionError(name + ' is missing')
    start = text.index('{', m.start()); depth = 1; end = start + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[m.start():end]


BODY = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "apple_agx_g3_copy_gate.h"
#include "umd_staging_sync.h"
typedef int HRESULT; typedef unsigned UINT; typedef int BOOL; typedef unsigned char BYTE;
typedef unsigned long long ULONGLONG; typedef int LONG; typedef unsigned D3DKMT_HANDLE;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005u)
#define DXGI_ERROR_DEVICE_HUNG ((HRESULT)0x887A0006u)
#define DXGI_ERROR_DEVICE_REMOVED ((HRESULT)0x887A0005u)
#define DXGI_ERROR_DEVICE_RESET ((HRESULT)0x887A0007u)
#define DXGI_ERROR_DRIVER_INTERNAL_ERROR ((HRESULT)0x887A0020u)
#define D3DDDIERR_DEVICEREMOVED ((HRESULT)0x88760870u)
#define SUCCEEDED(h) ((h)>=0)
#define FAILED(h) ((h)<0)
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define ADMISSION_UMD_ADAPTER_MAGIC 1u
#define ADMISSION_UMD_SETTLE_COPY 1
#define EXP1016_START(x)
#define EXP1016_NOTE(a,b,c)
struct LARGE_INTEGER { long long QuadPart; };
static int QueryPerformanceCounter(LARGE_INTEGER *v){ v->QuadPart=0; return 1; }
static LONG InterlockedIncrement(volatile LONG *v){ *v=*v+1; return *v; }
static const char *setting;
static unsigned GetEnvironmentVariableA(const char *, char *out, size_t n){
  if(!setting) return 0; strncpy(out,setting,n); return (unsigned)strlen(setting); }
struct D3DDDICB_ESCAPE { void *hDevice,*hContext; struct { UINT Value; } Flags; void *pPrivateDriverData; UINT PrivateDriverDataSize; };
struct CB { HRESULT (*pfnEscapeCb)(void *, D3DDDICB_ESCAPE *); };
struct H { void *handle; };
struct ADAPTER { UINT Magic; H RuntimeAdapter; };
struct SLOT { uint64_t Bytes, CanonicalGpuVa; BOOL Direct, Mapped, DownloadMissed, Queried; ULONGLONG MissedHash;
  BYTE *PrivateStaging, *HeapStagingShadow, *LockedBase; D3DKMT_HANDLE KernelAllocation; };
typedef SLOT ADMISSION_UMD_SCREEN_BUFFER;
struct ADMISSION_UMD_DEVICE { ADAPTER *Adapter; H RuntimeDevice; void *KernelContext; CB *KernelCallbacks;
  HRESULT GpuvaFailure; BOOL DrawTerminal, CopyBusy; UINT CopyBusyRetries, CopyBusySkipped; };
enum { AgxWaitCopyEscape };
static unsigned AdmissionUmdWaitBegin(int){ return 0; } static void AdmissionUmdWaitEnd(unsigned){}
static int AdmissionUmdGpuvaSettlePaging(ADMISSION_UMD_DEVICE *, int){ return 1; }
static void copy_escape_account(ADMISSION_UMD_DEVICE *, UINT, ULONGLONG){}
static void copy_escape_gate_account(ADMISSION_UMD_DEVICE *, UINT, UINT, UINT, ULONGLONG){}
static unsigned receipts; static UINT last_step;
static void AdmissionUmdDiagnostic(const char *n, HRESULT, const UINT *v, UINT){
  assert(!strcmp(n,"measure-copy-busy")); ++receipts; last_step=v[0]; }
static unsigned replaced;
static int replace_canonical(ADMISSION_UMD_DEVICE *, SLOT *){ ++replaced; return 0; }

/* The kernel: busy for the next `busy` requests, or refusing for good. */
static unsigned busy, escapes; static bool broken; static BYTE canonical[64];
static HRESULT kernel(void *, D3DDDICB_ESCAPE *e){
  auto *q=(APPLE_AGX_G3_COPY_REQUEST *)e->pPrivateDriverData; ++escapes;
  if(broken) return E_FAIL;
  assert(!(q->Reserved & ~APPLE_AGX_G3_COPY_RESERVED_MASK));
  if(busy){ --busy;
    if(!AppleAgxG3CopyAnswersBusy(62u,q->Reserved)) return E_FAIL;
    q->Reserved=APPLE_AGX_G3_COPY_RESULT_BUSY; return S_OK; }
  if(q->Operation==APPLE_AGX_G3_COPY_QUERY) q->ProcessGeneration=q->MappingGeneration=1;
  else if(q->Operation==APPLE_AGX_G3_COPY_UPLOAD) memcpy(canonical+q->Offset,q->Data,q->TransferBytes);
  else memcpy(q->Data,canonical+q->Offset,q->TransferBytes);
  q->Reserved=0; return S_OK; }
@@ESCAPE@@
static APPLE_AGX_G3_COPY_REQUEST payload;
static int transfer_slot(ADMISSION_UMD_DEVICE *d, SLOT *s, bool down, UINT *, ULONGLONG *){
  memset(&payload,0,sizeof(payload)); payload.GpuVa=s->CanonicalGpuVa;
  if(!query_canonical(d,s,&payload)) return 0;
  BYTE *cpu=s->Mapped ? s->LockedBase : s->PrivateStaging;
  payload.Operation=down?APPLE_AGX_G3_COPY_DOWNLOAD:APPLE_AGX_G3_COPY_UPLOAD;
  payload.TransferBytes=(UINT)s->Bytes;
  if(!down) memcpy(payload.Data,cpu,s->Bytes);
  if(!copy_escape(d,&payload)) return 0;
  if(down) memcpy(cpu,payload.Data,s->Bytes);
  return 1; }
@@SLOTS@@
int main(int argc, char **argv){
  ADAPTER a={ADMISSION_UMD_ADAPTER_MAGIC,{&a}}; CB cb={kernel};
  ADMISSION_UMD_DEVICE d={}; d.Adapter=&a; d.RuntimeDevice.handle=&d; d.KernelContext=&d; d.KernelCallbacks=&cb;
  BYTE cpu[64]; SLOT s={}; s.Bytes=64; s.CanonicalGpuVa=0x10000; s.Mapped=TRUE; s.LockedBase=cpu;
  if(argc>1){ /* the switch: the old answer, at once */
    setting=argv[1]; busy=1; assert(!download_slot(&d,&s,nullptr,nullptr));
    assert(escapes==1 && d.GpuvaFailure==E_FAIL && !s.DownloadMissed && replaced==1);
    puts("PASS"); return 0; }
  /* A short busy spell is only time. */
  memset(canonical,7,64); memset(cpu,1,64); busy=3;
  assert(download_slot(&d,&s,nullptr,nullptr)==1 && cpu[0]==7 && d.CopyBusyRetries==3 && last_step==1);
  /* Longer than the bound: the read is put off, the device has no error, and
   * the allocation that holds the GPU's result is not replaced. */
  memset(canonical,9,64); busy=ADMISSION_UMD_COPY_BUSY_ATTEMPTS;
  assert(download_slot(&d,&s,nullptr,nullptr)==2 && s.DownloadMissed && cpu[0]==7);
  assert(d.GpuvaFailure==S_OK && !d.CopyBusy && !d.DrawTerminal && d.CopyBusySkipped==1 && !replaced);
  /* The next submission must not upload the older copy over that result. */
  assert(upload_slot(&d,&s,nullptr,nullptr)==1 && canonical[0]==9 && cpu[0]==9 && !s.DownloadMissed);
  /* Unless the CPU wrote after the GPU: then its data wins. */
  memset(canonical,11,64); busy=ADMISSION_UMD_COPY_BUSY_ATTEMPTS;
  assert(download_slot(&d,&s,nullptr,nullptr)==2);
  memset(cpu,12,64);
  assert(upload_slot(&d,&s,nullptr,nullptr)==1 && canonical[0]==12 && !s.DownloadMissed);
  /* Still busy at that submission: nothing is uploaded, nothing fails. */
  memset(canonical,13,64); busy=2*ADMISSION_UMD_COPY_BUSY_ATTEMPTS;
  assert(download_slot(&d,&s,nullptr,nullptr)==2 && upload_slot(&d,&s,nullptr,nullptr)==1);
  assert(!busy && canonical[0]==13 && s.DownloadMissed);
  assert(upload_slot(&d,&s,nullptr,nullptr)==1 && cpu[0]==13);
  /* A batch whose own CPU data cannot reach the GPU is refused, with the
   * documented hung-device code and without replacing the allocation. */
  memset(cpu,14,64); busy=ADMISSION_UMD_COPY_BUSY_ATTEMPTS;
  assert(!upload_slot(&d,&s,nullptr,nullptr) && d.GpuvaFailure==DXGI_ERROR_DEVICE_HUNG && !replaced);
  /* CPU writes of a presentation surface: this picture only. */
  busy=ADMISSION_UMD_COPY_BUSY_ATTEMPTS;
  assert(upload_presentation_slot(&d,&s)==1 && d.GpuvaFailure==S_OK && last_step==4 && canonical[0]==13);
  assert(upload_presentation_slot(&d,&s)==1 && canonical[0]==14);
  /* A permanent refusal stays one, at the first answer. */
  broken=true; escapes=0;
  assert(!download_slot(&d,&s,nullptr,nullptr) && !s.DownloadMissed && FAILED(d.GpuvaFailure) && replaced==1);
  assert(!upload_presentation_slot(&d,&s) && escapes==2);
  puts("PASS");
}
'''


class CopyBusy(unittest.TestCase):
    def test_busy_is_bounded_time_or_one_picture(self):
        text = SRC.read_text()
        limit = re.search(r'#define ADMISSION_UMD_COPY_BUSY_ATTEMPTS \d+u', text).group(0)
        frame = r'#if defined\(APPLE_AGX_EXP907_FRAME_RECEIPT\).*?#endif\n'
        escape = '\n'.join([limit] + [function(text, n) for n in (
            'copy_busy_request', 'copy_busy_receipt', 'copy_escape', 'query_canonical')])
        slots = '\n'.join(function(text, n) for n in (
            'missed_copy', 'download_slot', 'upload_slot', 'upload_presentation_slot'))
        body = BODY.replace('@@ESCAPE@@', re.sub(frame, '', escape, flags=re.S)).replace('@@SLOTS@@', slots)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'busy.cpp'; exe = Path(tmp) / 'busy'
            src.write_text(body)
            built = subprocess.run(['clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                                    '-fsanitize=address,undefined',
                                    '-I', str(DRIVER / 'shared/include'),
                                    '-I', str(DRIVER / 'render-admission/umd/include'),
                                    str(src), '-o', str(exe)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            for args in ([], ['0']):
                ran = subprocess.run([str(exe)] + args, text=True, capture_output=True, timeout=30)
                self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == '__main__':
    unittest.main()
