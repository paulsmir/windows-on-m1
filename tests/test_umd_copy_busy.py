"""A busy kernel must cost bounded time, never the GPU's or the CPU's data (EXP3276).

After a GPU reset every CPU copy was refused with STATUS_DEVICE_BUSY. User mode
saw a plain E_FAIL, replaced or failed the allocation and marked the whole
backend failed: Explorer lost its device 11 times. The production functions run
here against a kernel that answers busy a given number of times (3 s each).

The invariant: after the GPU wrote and the download was missed, no CPU map may
succeed and no upload may touch the canonical copy until a download succeeded;
CPU writes of a presentation surface whose upload was missed stay the newest
content until an upload succeeded; one transfer call waits a few seconds in all.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

import umd_slot_mock  # umd_slot_array.h is on the include path

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/apple-agx'
SRC = DRIVER / 'render-admission/umd/src/umd_gpuva_windows.c'


def function(text, name):
    m = re.search(r'(?m)^(?:static )?(?:int|UINT|void|bool)\s*' + name + r'\([^;{]*\)\s*\{', text)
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
#include <cstdlib>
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
struct CB { HRESULT (*pfnEscapeCb)(void *, D3DDDICB_ESCAPE *); void *pfnLockCb, *pfnUnlockCb; };
struct H { void *handle; };
struct ADAPTER { UINT Magic; H RuntimeAdapter; };
typedef int (*RELEASE)(void *, void *, BOOL);
struct SLOT { uint64_t Token, Bytes, CanonicalGpuVa; BOOL Active, Direct, SystemDirect, Borrowed, Mapped, Transition, CopyHeld,
  GpuWritten, DownloadMissed, UploadMissed, Queried, UploadRingPending; UINT Flags, SubmissionHolds, SourceHolds;
  struct { BOOL Valid; } Sync; void *NativeBo; RELEASE NativeMapRelease;
  BYTE *PrivateStaging, *LockedBase; D3DKMT_HANDLE KernelAllocation, StagingAllocation; };
typedef SLOT ADMISSION_UMD_SCREEN_BUFFER;
#include "umd_slot_array.h"
struct ADMISSION_UMD_DEVICE { ADAPTER *Adapter; H RuntimeDevice; void *KernelContext; CB *KernelCallbacks;
  HRESULT GpuvaFailure; BOOL DrawTerminal, CopyBusy, CopyNoWait, CopyMayMiss; UINT UploadsPending; ULONGLONG CopyBusySpent;
  UINT CopyBusyRetries, CopyBusyMissed, CopyBusyDelayed, CopyBusyLost; int ScreenBufferLock; ADMISSION_UMD_SLOT_ARRAY<SLOT,3> ScreenBuffers; };
#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) 3u
#define AcquireSRWLockShared(x) (void)(x)
#define ReleaseSRWLockShared(x) (void)(x)
#define AcquireSRWLockExclusive(x) (void)(x)
#define ReleaseSRWLockExclusive(x) (void)(x)
#define MEM_COMMIT 1
#define MEM_RESERVE 2
#define MEM_RELEASE 4
#define PAGE_READWRITE 4
typedef size_t SIZE_T;
static void *VirtualAlloc(void *, size_t n, int, int){ return calloc(1,n); }
static int VirtualFree(void *p, int, int){ free(p); return 1; }
enum { AppleAgxWin32BufferGpuWrite=1 };
static ULONGLONG tick;
static ULONGLONG GetTickCount64(void){ return tick; }
static void Sleep(unsigned){ tick+=16; }
static SLOT *find_slot(ADMISSION_UMD_DEVICE *d, uint64_t t){ for(auto &s:d->ScreenBuffers) if(s.Active && s.Token==t) return &s; return nullptr; }
static int restore_residency(ADMISSION_UMD_DEVICE *, uint64_t){ return 1; }
static int touch_device(ADMISSION_UMD_DEVICE *, uint64_t){ return 1; }
enum { AgxWaitCopyEscape };
static unsigned AdmissionUmdWaitBegin(int){ return 0; } static void AdmissionUmdWaitEnd(unsigned){}
static int AdmissionUmdGpuvaSettlePaging(ADMISSION_UMD_DEVICE *, int){ return 1; }
static void copy_escape_account(ADMISSION_UMD_DEVICE *, UINT, ULONGLONG){}
static void copy_escape_gate_account(ADMISSION_UMD_DEVICE *, UINT, UINT, UINT, ULONGLONG){}
static UINT totals[4]; static unsigned receipts; static UINT last_step;
static void AdmissionUmdDiagnostic(const char *n, HRESULT, const UINT *v, UINT){
  if(!strncmp(n,"ddi-slot",8)) return;
  if(!strcmp(n,"measure-copy-busy-total")) { memcpy(totals,v,sizeof(totals)); return; }
  assert(!strcmp(n,"measure-copy-busy")); ++receipts; last_step=v[0]; }
static unsigned replaced;
static int replace_canonical(ADMISSION_UMD_DEVICE *, SLOT *){ ++replaced; return 0; }

/* The kernel: busy for the next `busy` requests, or refusing for good. `slow`:
 * each wait ends well after that many ms; a question without waiting then
 * finds it free every `poll`-th time (0 never). */
static unsigned busy, served, escapes, slow, poll, asked; static bool broken, old; static BYTE canonical[3][64];
static HRESULT kernel(void *, D3DDDICB_ESCAPE *e){
  auto *q=(APPLE_AGX_G3_COPY_REQUEST *)e->pPrivateDriverData; ++escapes;
  if(broken) return E_FAIL;
  assert(!(q->Reserved & ~APPLE_AGX_G3_COPY_RESERVED_MASK));
  const bool nowait=(q->Reserved & APPLE_AGX_G3_COPY_FLAG_NOWAIT)!=0;
  if(nowait && old) return E_FAIL;
  if(!busy && slow){ if(!nowait) tick+=slow; else if(!poll || ++asked%poll){ q->Reserved=APPLE_AGX_G3_COPY_RESULT_BUSY; return S_OK; } }
  if(served) --served; else if(busy){ --busy; if(!nowait) tick+=3000;
    if(!AppleAgxG3CopyAnswersBusy(62u,q->Reserved)) return E_FAIL;
    q->Reserved=APPLE_AGX_G3_COPY_RESULT_BUSY; return S_OK; }
  BYTE *const mine=canonical[(q->GpuVa>>16)-1u];
  if(q->Operation==APPLE_AGX_G3_COPY_QUERY) q->ProcessGeneration=q->MappingGeneration=1;
  else if(q->Operation==APPLE_AGX_G3_COPY_UPLOAD) memcpy(mine+q->Offset,q->Data,q->TransferBytes);
  else memcpy(q->Data,mine+q->Offset,q->TransferBytes);
  q->Reserved=0; return S_OK; }
@@ESCAPE@@
static APPLE_AGX_G3_COPY_REQUEST payload;
/* Two chunks: a miss may leave the CPU copy half updated. */
static int transfer_slot(ADMISSION_UMD_DEVICE *d, SLOT *s, bool down, UINT *, ULONGLONG *){
  if(!down && s->Sync.Valid && !s->Mapped && !s->Direct) return 1;
  s->Sync.Valid=FALSE;
  memset(&payload,0,sizeof(payload)); payload.GpuVa=s->CanonicalGpuVa;
  int ok=query_canonical(d,s,&payload);
  BYTE *cpu=s->Mapped ? s->LockedBase : s->PrivateStaging;
  for(UINT at=0;ok && at<s->Bytes;at+=32){
    payload.Operation=down?APPLE_AGX_G3_COPY_DOWNLOAD:APPLE_AGX_G3_COPY_UPLOAD;
    payload.Offset=at; payload.TransferBytes=32;
    if(!down) memcpy(payload.Data,cpu+at,32);
    ok=copy_escape(d,&payload);
    if(ok && down) memcpy(cpu+at,payload.Data,32); }
  if(ok) s->Sync.Valid=TRUE;
  if(s->Borrowed && s->Mapped) { s->Mapped=FALSE; s->LockedBase=nullptr; } /* as the production release of a shadow map */
  return ok; }
@@SLOTS@@
static int released(void *, void *, BOOL){ return 1; }
static ADMISSION_UMD_DEVICE d; static BYTE cpu[3][64];
static SLOT *fresh(void){
  ADAPTER *a=d.Adapter; CB *cb=d.KernelCallbacks; memset(&d,0,sizeof(d));
  d.Adapter=a; d.RuntimeDevice.handle=&d; d.KernelContext=&d; d.KernelCallbacks=cb; busy=0; replaced=0;
  for(unsigned i=0;i<3;++i){ SLOT &s=d.ScreenBuffers[i]; s.Active=TRUE; s.Token=i+1; s.Bytes=64; s.CanonicalGpuVa=0x10000u*(i+1);
    s.KernelAllocation=i+1; s.Queried=TRUE; s.PrivateStaging=cpu[i]; s.Flags=AppleAgxWin32BufferGpuWrite; s.Sync.Valid=TRUE;
    memset(cpu[i],1,64); memset(canonical[i],1,64); }
  return &d.ScreenBuffers[0]; }
/* As ScreenMapBuffer/UnmapBuffer: no pointer without both prepare steps. */
static BYTE *map(SLOT *s){
  if(!AdmissionUmdGpuvaPrepareCpuMap(&d,s->Token) || !AdmissionUmdGpuvaPrepareDirectMap(&d,s->Token)) return nullptr;
  s->Mapped=TRUE; return s->LockedBase=s->PrivateStaging; }
static int unmap(SLOT *s){ s->Mapped=FALSE; s->LockedBase=nullptr; if(!s->Direct) s->Sync.Valid=FALSE;
  return AdmissionUmdGpuvaFinishDirectMap(&d,s->Token); }
static int submit(SLOT *s){ s->CopyHeld=TRUE; const int ok=transfer_held(&d,false); s->CopyHeld=FALSE; return ok; }
static bool all(const BYTE *p, BYTE v){ for(int i=0;i<64;++i) if(p[i]!=v) return false; return true; }
int main(int argc, char **argv){
  ADAPTER a={ADMISSION_UMD_ADAPTER_MAGIC,{&a}}; CB cb={kernel,&a,&a}; d.Adapter=&a; d.KernelCallbacks=&cb;
  const unsigned forever=1000u; SLOT *s=fresh();
  if(argc>1){ /* the switch: the old answer, at once */
    setting=argv[1]; busy=1; s->GpuWritten=TRUE;
    assert(!map(s) && escapes==1 && d.GpuvaFailure==E_FAIL && !d.CopyBusy && replaced==1);
    puts("PASS"); return 0; }
  /* A short busy spell is only time. */
  memset(canonical[0],7,64); s->GpuWritten=TRUE; busy=1;
  BYTE *p=map(s); assert(p && all(p,7) && !s->GpuWritten && d.CopyBusyRetries==1 && last_step==1);
  /* The GPU wrote, the download is missed, the program wants to write a byte:
   * no pointer, a bounded wait, the pending result and its allocation kept. */
  for(unsigned good=0;good<3;++good){
    s=fresh(); memset(canonical[0],9,64); s->GpuWritten=TRUE;
    served=good; /* query, first chunk: the CPU copy ends half updated */
    busy=forever; const ULONGLONG start=tick;
    p=map(s);
    assert(!p && tick-start<=2u*ADMISSION_UMD_COPY_BUSY_BUDGET_MS);
    assert(s->GpuWritten && s->DownloadMissed && d.CopyBusy && d.GpuvaFailure==DXGI_ERROR_DEVICE_HUNG);
    assert(!replaced && !d.DrawTerminal && d.CopyBusyMissed==1 && all(canonical[0],9));
    /* A submission that uses the surface sends nothing of the older copy. */
    busy=0; assert(submit(s) && all(canonical[0],9) && s->DownloadMissed);
    /* The kernel answers again: the program gets the result and may write. */
    p=map(s); assert(p && all(p,9) && !s->DownloadMissed); p[5]=3; assert(unmap(s));
    assert(submit(s) && canonical[0][5]==3 && canonical[0][4]==9 && canonical[0][63]==9); }
  /* A copy already mapped cannot be hidden from the program: the submission
   * fails, after one wait however many slots are due. */
  s=fresh();
  for(auto &x:d.ScreenBuffers){ x.Mapped=TRUE; x.LockedBase=x.PrivateStaging; x.GpuWritten=x.CopyHeld=TRUE; }
  busy=forever; ULONGLONG start=tick;
  assert(!transfer_held(&d,true) && s->GpuWritten && tick-start<=2u*ADMISSION_UMD_COPY_BUSY_BUDGET_MS);
  /* and nothing older is uploaded over the result */
  assert(!upload_slot(&d,s,nullptr,nullptr) && all(canonical[0],1));
  /* A batch whose own CPU data cannot reach the GPU is refused, with the
   * hung-device code and without replacing the allocation. */
  s=fresh(); p=map(s); memset(p,14,64); assert(unmap(s)); busy=forever;
  assert(!submit(s) && d.GpuvaFailure==DXGI_ERROR_DEVICE_HUNG && !replaced && !s->UploadMissed);
  /* Presentation shadow: a one-time CPU write whose upload is missed stays. */
  for(int way=0;way<3;++way){
    s=fresh(); s->Direct=s->Borrowed=TRUE; s->NativeBo=s; s->NativeMapRelease=released; memset(canonical[0],20,64);
    p=map(s); assert(p && all(p,20)); p[0]=21; busy=forever;
    assert(unmap(s) && s->UploadMissed && d.GpuvaFailure==S_OK && last_step==4 && all(canonical[0],20));
    if(way==0){ busy=0; assert(AdmissionUmdGpuvaPublishDirectMap(&d,1)); }            /* the next present */
    else if(way==1){ busy=0; assert(submit(s)); }                                     /* the next batch */
    else { p=map(s); assert(p && p[0]==21 && p[1]==20 && s->UploadMissed); p[1]=22;   /* mapped while still busy */
           busy=0; assert(unmap(s) && canonical[0][1]==22); }
    assert(!s->UploadMissed && canonical[0][0]==21 && canonical[0][2]==20 && last_step==5); }
  /* The GPU's picture is due in the shadow and the kernel is busy: no map. */
  s=fresh(); s->Direct=s->Borrowed=TRUE; memset(canonical[0],30,64); busy=forever;
  assert(!map(s) && s->DownloadMissed && all(canonical[0],30));
  busy=0; assert(map(s) && s->LockedBase[0]==30);
  /* The same surface left idle: the device's next flush sends the write, at the
   * cost of one question while the kernel is busy; a surface in use is left. */
  s=fresh(); s->Direct=s->Borrowed=TRUE; s->NativeBo=s; s->NativeMapRelease=released;
  p=map(s); p[0]=41; busy=forever; assert(unmap(s) && s->UploadMissed && d.UploadsPending==1);
  start=tick; escapes=0; AdmissionUmdGpuvaRetryUploads(&d);
  assert(tick==start && escapes==1 && s->UploadMissed && d.UploadsPending==1 && d.CopyBusyDelayed==1 && d.GpuvaFailure==S_OK && !d.CopyNoWait);
  busy=0; s->SubmissionHolds=1; AdmissionUmdGpuvaRetryUploads(&d); assert(s->UploadMissed); s->SubmissionHolds=0;
  assert(submit(&d.ScreenBuffers[1]) && !s->UploadMissed && !d.UploadsPending && canonical[0][0]==41);
  /* Destroyed while pending: one attempt, which may wait once. */
  p=map(s); p[0]=42; busy=forever; assert(unmap(s) && s->UploadMissed);
  start=tick; escapes=0; AdmissionUmdGpuvaLastUpload(&d,s); assert(escapes==1 && tick-start==3000 && s->UploadMissed);
  busy=0; AdmissionUmdGpuvaLastUpload(&d,s); assert(!s->UploadMissed && canonical[0][0]==42);
  /* A lasting refusal ends the attempts without touching the device. */
  p=map(s); busy=forever; assert(unmap(s) && s->UploadMissed); busy=0; broken=true;
  AdmissionUmdGpuvaRetryUploads(&d); broken=false;
  assert(!s->UploadMissed && !d.UploadsPending && d.CopyBusyLost==1 && d.GpuvaFailure==S_OK);
  /* Waits that end in a copy use up the budget as well. Then a momentary busy
   * answer (any paging on the adapter) costs milliseconds, not the device. */
  s=fresh(); s->GpuWritten=TRUE; memset(canonical[0],60,64); slow=2900; poll=3; start=tick;
  p=map(s); assert(p && all(p,60) && !s->GpuWritten && !d.CopyBusy && tick-start<=2u*ADMISSION_UMD_COPY_BUSY_BUDGET_MS);
  /* A kernel that is never free again ends the call after the grace. */
  s=fresh(); s->GpuWritten=TRUE; poll=0; start=tick;
  assert(!map(s) && s->GpuWritten && d.CopyBusy && tick-start<=2u*ADMISSION_UMD_COPY_BUSY_BUDGET_MS); slow=0;
  /* An older kernel that refuses the bit: still busy, never a bad allocation. */
  s=fresh(); s->GpuWritten=TRUE; memset(canonical[0],62,64); busy=forever; old=true;
  assert(!map(s) && d.CopyBusy && !replaced && s->GpuWritten && d.GpuvaFailure==DXGI_ERROR_DEVICE_HUNG);
  old=false; busy=0; p=map(s); assert(p && all(p,62));
  /* A map that sends a kept picture first: the download has its own budget. */
  s=fresh(); s->Direct=s->Borrowed=TRUE; s->NativeBo=s; s->NativeMapRelease=released;
  p=map(s); p[0]=61; busy=forever; assert(unmap(s) && s->UploadMissed); busy=0; slow=1500;
  p=map(s); assert(p && p[0]==61 && canonical[0][0]==61 && !s->UploadMissed); slow=0;
  /* A map that must not block asks once; an older kernel costs one wait. */
  s=fresh(); s->GpuWritten=TRUE; busy=forever; d.CopyNoWait=TRUE; start=tick; escapes=0;
  assert(!map(s) && d.CopyBusy && escapes==1 && tick==start && !d.CopyBusyMissed && s->GpuWritten);
  old=true; escapes=0; assert(!map(s) && d.CopyBusy && escapes==2 && tick-start==3000);
  old=false; busy=0; d.CopyNoWait=FALSE; s->GpuWritten=TRUE; memset(canonical[0],50,64);
  p=map(s); assert(p && p[0]==50);
  s=fresh(); s->Direct=s->Borrowed=TRUE; busy=forever; assert(!map(s)); busy=0;
  AdmissionUmdGpuvaCopyBusyTotals(&d); assert(totals[1]==1 && !totals[2]);
  /* A permanent refusal stays one, at the first answer. */
  s=fresh(); s->GpuWritten=TRUE; broken=true; escapes=0;
  assert(!map(s) && !d.CopyBusy && FAILED(d.GpuvaFailure) && replaced==1 && escapes==1);
  puts("PASS");
}
'''


class CopyBusy(unittest.TestCase):
    def test_a_missed_copy_never_costs_data(self):
        text = SRC.read_text()
        limit = '\n'.join(re.findall(r'#define ADMISSION_UMD_COPY_BUSY_\w+ \d+u', text))
        frame = r'#if defined\(APPLE_AGX_EXP907_FRAME_RECEIPT\).*?#endif\n'
        escape = '\n'.join([limit] + [function(text, n) for n in (
            'copy_busy_request', 'copy_busy_receipt', 'copy_escape', 'query_canonical')])
        slots = '\n'.join(function(text, n) for n in (
            'download_slot', 'upload_slot', 'upload_presentation_slot', 'AdmissionUmdGpuvaRetryUploads',
            'AdmissionUmdGpuvaLastUpload', 'AdmissionUmdGpuvaCopyBusyTotals',
            'direct_shadow_slot', 'cpu_quiet', 'download_due', 'transfer_held', 'AdmissionUmdGpuvaPrepareDirectMap',
            'AdmissionUmdGpuvaFinishDirectMap', 'AdmissionUmdGpuvaPublishDirectMap', 'AdmissionUmdGpuvaPrepareCpuMap'))
        slots = re.sub(r'#ifdef APPLE_AGX_NATIVE_STAGING.*?#endif\n', '', re.sub(frame, '', slots, flags=re.S), flags=re.S)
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
