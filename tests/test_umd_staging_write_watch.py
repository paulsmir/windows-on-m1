"""EXP1083: a write-watched private staging copy skips the change hash.

EXP1081 DWM: the per-submission staging check hashed 31.0 GB (4992 checks,
1.28 ms each, 6.38 s) to learn that mapped slots were unchanged. Private
staging is ordinary process memory, so it is allocated with MEM_WRITE_WATCH.
Invariants:
- a watched copy recorded as synchronized with no page written since is
  unchanged without reading it;
- a written page, an unwatched copy, a temporary VidMm lock or a failed
  GetWriteWatch falls back to the content hash (written-but-equal content is
  still unchanged and cleans the watch; changed content keeps it dirty);
- an invalid record always needs an upload;
- every successful transfer records the hash and then cleans the watch, so
  writes made before the record are never lost after it.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'drivers/apple-agx/render-admission/umd/src/umd_gpuva_windows.c'
INC = ROOT / 'drivers/apple-agx/render-admission/umd/include'


def function(text, name):
    m = re.search(r'(?m)^static [A-Za-z0-9_ *]+?\b' + name + r'\([^;{]*\)\s*\{', text)
    if not m:
        return ''
    start = text.index('{', m.start()); depth = 1; end = start + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[m.start():end]


BODY = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "umd_staging_sync.h"
#include "umd_cpu_access.h"
typedef int BOOL; typedef unsigned UINT; typedef unsigned D3DKMT_HANDLE; typedef unsigned char BYTE;
typedef void *PVOID; typedef uintptr_t ULONG_PTR; typedef unsigned long ULONG; typedef size_t SIZE_T;
typedef long HRESULT;
#define TRUE 1
#define S_OK 0L
#define E_FAIL -5L
#define FALSE 0
#define SUCCEEDED(h) ((h) >= 0)
#define FAILED(h) ((h) < 0)
#define EXP1016_START(name) do {} while(0)
#define EXP1016_NOTE(kind,bytes,name) do {} while(0)
static unsigned hashes;
static unsigned long long counting_hash(const void *d, unsigned long long n) {
  ++hashes; return AdmissionUmdStagingHash(d, n); }
#define AdmissionUmdStagingHash counting_hash
struct D3DDDICB_LOCK { D3DKMT_HANDLE hAllocation; struct { unsigned LockEntire, ReadOnly, Value; } Flags; void *pData; };
struct D3DDDICB_UNLOCK { UINT NumAllocations; const D3DKMT_HANDLE *phAllocations; };
static BYTE vidmm[17u<<20];
static bool fail_lock, fail_unlock;
static bool two_way, wait_fails; static unsigned olds, twos, un_two, waited; static int held;
static HRESULT lock_cb(void *, D3DDDICB_LOCK *l) { assert(!held); ++olds; held = fail_lock ? 0 : 1; l->pData = fail_lock ? nullptr : vidmm; return fail_lock ? -1 : 0; }
static HRESULT unlock_cb(void *, D3DDDICB_UNLOCK *) { return fail_unlock ? -1 : 0; }
struct CALLBACKS { HRESULT (*pfnLockCb)(void *, D3DDDICB_LOCK *); HRESULT (*pfnUnlockCb)(void *, D3DDDICB_UNLOCK *); void *pfnLock2Cb, *pfnUnlock2Cb; };
struct ADMISSION_UMD_SCREEN_BUFFER { BOOL Mapped, Borrowed, WriteWatch; PVOID LockedBase; BYTE *PrivateStaging;
  D3DKMT_HANDLE StagingAllocation; unsigned long long Bytes; ADMISSION_UMD_STAGING_SYNC Sync; unsigned long long Token; ADMISSION_UMD_CPU_ACCESS CpuAccess; BOOL Lock2Held, FailedCpuLock; UINT Flags; unsigned long long LastUseFence; };
enum { AppleAgxWin32BufferShareable = 0x100 };
struct ADMISSION_UMD_DEVICE { const CALLBACKS *KernelCallbacks; struct { void *handle; } RuntimeDevice;
  int ScreenBufferLock; BOOL DrawTerminal; ADMISSION_UMD_SCREEN_BUFFER *Watched; };
/* the kernel: one lock kind at a time, each with its own unlock */
#include "umd_lock2.h"
static int way;
static int AdmissionUmdScreenLock2Way(const ADMISSION_UMD_DEVICE *, const ADMISSION_UMD_SCREEN_BUFFER *) { return way; }
static int AdmissionUmdGpuvaWaitLastUse(ADMISSION_UMD_DEVICE *, uint64_t fence) { assert(!held && fence == 44); ++waited; return !wait_fails; }
static BOOL AdmissionUmdScreenLock2(ADMISSION_UMD_DEVICE *, const ADMISSION_UMD_SCREEN_BUFFER *, UINT site, D3DDDICB_LOCK *l) {
  assert(!held && site == AgxWaitLockHash && l->hAllocation == 5); if (!two_way) return FALSE; ++twos; held = 2; l->pData = vidmm; return TRUE; }
static HRESULT AdmissionUmdScreenUnlock(ADMISSION_UMD_DEVICE *, D3DKMT_HANDLE a, BOOL two) {
  assert(a == 5 && held == (two ? 2 : 1)); if (two) ++un_two; if (fail_unlock) return -1; held = 0; return 0; }
static void AcquireSRWLockExclusive(int *) {}
static void ReleaseSRWLockExclusive(int *) {}
static bool dirty, watch_fails; static unsigned resets;
static UINT GetWriteWatch(ULONG, PVOID, SIZE_T, PVOID *pages, ULONG_PTR *count, ULONG *) {
  if (watch_fails) return 1;
  if (!dirty) *count = 0; else { *pages = nullptr; *count = 1; }
  return 0;
}
static UINT ResetWriteWatch(PVOID, SIZE_T) { dirty = false; ++resets; return 0; }
typedef void VOID; typedef unsigned long long APPLE_AGX_U64;
static ADMISSION_UMD_SCREEN_BUFFER *AdmissionUmdScreenFind(ADMISSION_UMD_DEVICE *d, APPLE_AGX_U64 token) {
  return d->Watched && d->Watched->Token==token ? d->Watched : nullptr;
}
typedef unsigned long long ULONGLONG;
@@EVENT@@
@@FUNCS@@
int main() {
  static BYTE staging[4096];
  CALLBACKS cb = {lock_cb, unlock_cb};
  ADMISSION_UMD_DEVICE device = {&cb, {nullptr}, 0, FALSE};
  ADMISSION_UMD_SCREEN_BUFFER slot = {TRUE, FALSE, TRUE, staging, staging, 5u, sizeof(staging), {}};
  AdmissionUmdStagingRecord(&slot.Sync, AdmissionUmdStagingHash(staging, sizeof(staging)), sizeof(staging));
  hashes = 0;
  /* Clean watch: unchanged, nothing read. */
  assert(staging_unchanged(&device, &slot) == 1 && hashes == 0);
  /* Written with equal content: hashed once, unchanged, watch cleaned. */
  dirty = true; staging[7] = 0;
  assert(staging_unchanged(&device, &slot) == 1 && hashes == 1 && !dirty && resets == 1);
  /* Written with new content: an upload is needed and the watch stays dirty. */
  dirty = true; staging[7] = 9;
  assert(staging_unchanged(&device, &slot) == 0 && hashes == 2 && dirty && resets == 1);
  /* A failed GetWriteWatch counts as written. */
  watch_fails = true; dirty = false;
  assert(staging_unchanged(&device, &slot) == 0 && hashes == 3);
  watch_fails = false;
  /* Unwatched private staging always hashes. */
  slot.WriteWatch = FALSE; dirty = false;
  assert(staging_unchanged(&device, &slot) == 0 && hashes == 4);
  slot.WriteWatch = TRUE;
  /* A mapped slot whose map is not the private staging is not watched. */
  BYTE other[4096] = {1};
  slot.LockedBase = other; dirty = false;
  assert(staging_unchanged(&device, &slot) == 0 && hashes == 5);
  slot.LockedBase = staging;
  /* An invalid record always uploads, without reading. */
  AdmissionUmdStagingInvalidate(&slot.Sync); dirty = false;
  assert(staging_unchanged(&device, &slot) == 0 && hashes == 5);
  /* WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
   * Actual temporary LockCb success counts even without a published native
   * map; failed Unlock retains the lock, failed Lock adds no success. */
  slot={};slot.Token=7;slot.Bytes=sizeof(vidmm);slot.StagingAllocation=5;device.Watched=&slot;
  AdmissionUmdStagingRecord(&slot.Sync, AdmissionUmdStagingHash(vidmm,sizeof(vidmm)),sizeof(vidmm));
  assert(staging_unchanged(&device,&slot)==1);
  assert(slot.CpuAccess.Locks==1 && !slot.CpuAccess.ActiveLocks && !slot.CpuAccess.Maps);
  fail_lock=true;assert(staging_unchanged(&device,&slot)==0);
  assert(slot.CpuAccess.Locks==1 && !slot.CpuAccess.ActiveLocks);
  fail_lock=false;fail_unlock=true;assert(staging_unchanged(&device,&slot)==-1);
  assert(slot.CpuAccess.Locks==2 && slot.CpuAccess.ActiveLocks==1 && !slot.CpuAccess.Maps);
  assert(slot.Mapped && slot.LockedBase==vidmm && device.DrawTerminal);
  /* The way that was taken is the way back, also when the unlock fails; a busy
   * copy waits for its own fence, and a lost device takes no lock at all. */
  auto fresh = [&] { slot={};slot.Token=7;slot.Bytes=sizeof(vidmm);slot.StagingAllocation=5;slot.LastUseFence=44;device.DrawTerminal=FALSE;
    AdmissionUmdStagingRecord(&slot.Sync, AdmissionUmdStagingHash(vidmm,sizeof(vidmm)),sizeof(vidmm));
    held=0;olds=twos=un_two=waited=0;fail_unlock=fail_lock=wait_fails=false;two_way=true; };
  fresh();way=ADMISSION_UMD_LOCK2_WAY_NOW;assert(staging_unchanged(&device,&slot)==1 && twos==1 && un_two==1 && !olds && !waited && !held && !slot.Lock2Held);
  fresh();way=ADMISSION_UMD_LOCK2_WAY_WAIT;assert(staging_unchanged(&device,&slot)==1 && twos==1 && waited==1 && !olds && !held);
  fresh();wait_fails=true;assert(staging_unchanged(&device,&slot)==0 && !twos && !olds && waited==1);
  fresh();fail_unlock=true;assert(staging_unchanged(&device,&slot)==-1 && slot.Mapped && slot.Lock2Held && held==2 && device.DrawTerminal);
  fresh();two_way=false;assert(staging_unchanged(&device,&slot)==1 && olds==1 && !un_two && !held);
  /* A copy of several devices, held the new way by another one: the old way is refused. */
  int some=0;cb.pfnLock2Cb=cb.pfnUnlock2Cb=&some;
  fresh();way=ADMISSION_UMD_LOCK2_WAY_OLD;slot.Borrowed=TRUE;fail_lock=true;assert(staging_unchanged(&device,&slot)==1 && olds==1 && twos==1 && un_two==1 && !held);
  fresh();slot.Flags=AppleAgxWin32BufferShareable;fail_lock=true;assert(staging_unchanged(&device,&slot)==1 && olds==1 && twos==1 && waited==1 && un_two==1 && !held);
  fresh();slot.Flags=AppleAgxWin32BufferShareable;fail_lock=wait_fails=true;assert(staging_unchanged(&device,&slot)==0 && olds==1 && !twos);
  fresh();fail_lock=true;assert(staging_unchanged(&device,&slot)==0 && olds==1 && !twos);
  puts("EXP1083 staging write watch: PASS");
  return 0;
}
'''


class StagingWriteWatch(unittest.TestCase):
    def test_unwritten_watched_staging_skips_the_hash(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? Temporary successful locks must count independently of native maps; failed unlock must retain active-lock evidence without changing write-watch decisions."""
        text = SRC.read_text()
        funcs = '\n'.join(function(text, n) for n in (
            'staging_watched', 'staging_written', 'staging_clean', 'staging_lock', 'staging_unchanged'))
        self.assertIn('staging_written(', funcs, 'write watch check is missing')
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'replay.cpp'; exe = Path(tmp) / 'replay'
            from test_umd_deallocated_slot_no_evict import function as extract
            screen = (SRC.parent/'umd_win32_screen.c').read_text()
            event = extract(screen, 'AdmissionUmdScreenCpuAccessEvent')
            # EXP1918U3 live rows: the receipt itself is covered by test_umd_cpu_access
            event = ('static void AdmissionUmdScreenCpuAccessReceipt(ADMISSION_UMD_DEVICE *, '
                     'const ADMISSION_UMD_SCREEN_BUFFER *, HRESULT, UINT) {}\n') + event + '\n' + extract(screen, 'AdmissionUmdScreenLock2Shared')
            src.write_text(BODY.replace('@@FUNCS@@', funcs).replace('@@EVENT@@', event))
            built = subprocess.run(['clang++', '-std=c++17', '-include', str(ROOT/'tests/d3d12_wait_disabled_fixture.h'), '-Wall', '-Wextra', '-Wno-unused-function',
                                    '-Wno-missing-field-initializers', '-I', str(INC),
                                    '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            ran = subprocess.run([str(exe)], text=True, capture_output=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn('EXP1083 staging write watch: PASS', ran.stdout)

    def test_record_then_clean_and_watched_allocation(self):
        text = SRC.read_text()
        transfer = function(text, 'transfer_slot')
        self.assertLess(transfer.index('AdmissionUmdStagingRecord('), transfer.index('staging_clean(slot,address)'))
        screen = (ROOT / 'drivers/apple-agx/render-admission/umd/src/umd_win32_screen.c').read_text()
        self.assertIn('MEM_COMMIT | MEM_RESERVE | MEM_WRITE_WATCH', screen)
        self.assertIn('slot->WriteWatch = writeWatch;', screen)


if __name__ == '__main__':
    unittest.main()
