"""APPLE_AGX_D3D12_LOCK2: pfnLock2Cb for buffers that are proven idle.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- pfnLock2Cb on a buffer the GPU may still use: that call does not wait, so the
  CPU would write into running work;
- a removed device (its fence reads all ones) taken as a proof that it is idle;
- a buffer unlocked with the call of the other way, or locked both ways: the
  kernel refuses the one, and the other leaves the address locked for ever;
- a refused pfnLock2Cb that loses the map instead of falling back;
- the map-time proof left out for a buffer that is known to be outside the pool,
  or without the submission being told to bring the repairs for it;
- any change at all while the switch is 0, a switch that does not turn it off, or a
  default other than 2;
- a receipt that takes a map without a lock for one that Windows refused;
- once a queue has deferred work, a pfnLockCb of a map or of a staging copy: it
  waits for a Present that only our worker can release, which may be the caller;
- there, a busy buffer locked before its own work ended, or its map granted after
  the wait failed; and a staging copy unlocked by the other way.
The production map, unmap, lock, unlock and proof bodies run against a kernel
that keeps the lock kind of the allocation and knows what the GPU still uses.
"""
import re
import unittest

import test_umd_direct_map_residency as residency
from test_umd_cpu_pool_rehome import UMD as GPUVA
from test_umd_deallocated_slot_no_evict import function

SCREEN = (GPUVA.parent / 'umd_win32_screen.c').read_text()

BODY = '#define _WIN64 1\n' + r'''static unsigned lock2_rejects;
#ifdef APPLE_AGX_NATIVE_STAGING
static int AdmissionUmdGpuvaWaitNativeStaging(ADMISSION_UMD_DEVICE *, uint64_t) { return 1; }
#endif
static unsigned way[6]; /* the last measure-map-lock2-wait */
static void told(const char *name, HRESULT, const UINT *v, UINT n) {
 if (!strcmp(name, "reject-lock2")) ++lock2_rejects;
 if (!strcmp(name, "measure-map-lock2-wait")) { assert(n == 6); for (unsigned i = 0; i < 6; ++i) way[i] = v[i]; } }
#define AdmissionUmdDiagnostic(name, ...) told(name, __VA_ARGS__)
''' + residency.EXTRA[:residency.EXTRA.index('int main() {')] + r'''
static int kind; /* what the kernel holds: 0 none, 1 Lock, 2 Lock2 */
static unsigned one, two, un1, un2, refuse2, null2, placed_out, unpublished;
static unsigned long long gpu, busy_until; /* the work that uses the buffer */
static unsigned refuse1; /* another device holds it with pfnLock2Cb */
static HRESULT k_lock(HANDLE, D3DDDICB_LOCK *r) {
 if (refuse1) { ++one; ++locks; return E_FAIL; }
 assert(!kind && lock_outside); ++one; ++locks; gpu = gpu < busy_until ? busy_until : gpu; /* it waits */
 kind = 1; r->pData = data; return S_OK; }
static HRESULT k_unlock(HANDLE, D3DDDICB_UNLOCK *r) {
 assert(kind == 1 && r->NumAllocations == 1 && *r->phAllocations == 0x100); ++un1; if (fail_unlock) return E_FAIL; kind = 0; return S_OK; }
static HRESULT k_lock2(HANDLE, D3DDDICB_LOCK2 *r) {
 assert(!kind && lock_outside && r->hAllocation == 0x100 && !r->Flags.Value); ++two; locks += !refuse2 && !null2 && !refuse1; /* one interval for both tries */
 assert(gpu != ~0ull && gpu >= busy_until && "Lock2 on a buffer the GPU still uses");
 if (refuse2) return E_FAIL; kind = 2; r->pData = null2 ? NULL : data; return S_OK; }
static HRESULT k_unlock2(HANDLE, D3DDDICB_UNLOCK2 *r) {
 assert(kind == 2 && r->hAllocation == 0x100); ++un2; if (fail_unlock) return E_FAIL; kind = 0; return S_OK; }
static HRESULT k_query(HANDLE, D3DDDICB_ESCAPE *e) {
 ++queries; auto *q = (APPLE_AGX_G3_NATIVE_QUERY *)e->pPrivateDriverData; assert(kind);
 if (escape_fail) return E_FAIL;
 if (q->Version == APPLE_AGX_G3_NATIVE_QUERY_PLACEMENT_VERSION) {
  q->Reserved2 = placed_out ? 3ull << 32 | 5 : unpublished ? 0 : 8;
  q->Ready = !placed_out && !unpublished;
  q->Reason = placed_out ? APPLE_AGX_G3_NATIVE_QUERY_NOT_POOL : unpublished ? APPLE_AGX_G3_NATIVE_QUERY_NOT_RESIDENT : 0;
  return S_OK; }
 q->Ready = !reject_pool; q->Reason = reject_pool ? 0x102u : 0u; return S_OK; }
static unsigned own_waits, lost;
static int AdmissionUmdGpuvaWaitLastUse(ADMISSION_UMD_DEVICE *, uint64_t fence) {
 assert(lock_outside && !kind); ++own_waits; if (lost) { ++locks; /* the wait is what the slow row counts */ return 0; } if (gpu < fence) gpu = fence; return 1; }
struct Bench {
 CB cb = {}; ADAPTER a = {ADMISSION_UMD_ADAPTER_MAGIC, {(HANDLE)1}}; ADMISSION_UMD_DEVICE d = {}; SLOT &s; void *address = NULL;
 explicit Bench(UINT mode) : s(d.ScreenBuffers[0]) {
  cb.pfnMakeResidentCb = mk; cb.pfnEvictCb = ev; cb.pfnLockCb = k_lock; cb.pfnUnlockCb = k_unlock; cb.pfnEscapeCb = k_query;
  cb.pfnLock2Cb = k_lock2; cb.pfnUnlock2Cb = k_unlock2;
  d.Magic = ADMISSION_UMD_DEVICE_MAGIC; d.PagingQueue = (HANDLE)1; d.KernelCallbacks = &cb; d.DirectCpuPool = TRUE; d.Adapter = &a;
  d.KernelContext = (HANDLE)2; d.RuntimeDevice.handle = (HANDLE)3; d.RenderFenceAddress = &gpu; d.Lock2Mode = mode; current = &d;
  s.Active = TRUE; s.Token = 10; s.KernelAllocation = 0x100; s.SystemDirect = TRUE; s.Bytes = 65536; s.Flags = 3; s.CanonicalGpuVa = 0x10000; s.Resident = TRUE;
  kind = 0; one = two = un1 = un2 = refuse2 = null2 = placed_out = unpublished = locks = lock_receipts = queries = touches = 0; gpu = 100; busy_until = 0;
  own_waits = lost = refuse1 = 0;
  reject_pool = escape_fail = fail_unlock = deferred = touch_fail = touch_refuse = false; }
 int map() { return AdmissionUmdScreenMapBuffer(&d, 10, 0, 4, 3, &address); }
 int unmap() { return AdmissionUmdScreenUnmapBuffer(&d, 10); }
 void way(unsigned l, unsigned l2) { /* one whole map and unmap */
  one = two = un1 = un2 = 0; assert(map() && address == data && s.Mapped && !s.Transition && s.Lock2Held == (l2 != 0 && !l));
  assert(unmap() && !s.Mapped && !s.Lock2Held && !kind && one == l && two == l2 && un1 == l && un2 == (l ? 0 : l2)); }
};
int main() {
 assert(AdmissionUmdLock2Mode('0') == 0 && AdmissionUmdLock2Mode('1') == 1 && AdmissionUmdLock2Mode('2') == 2);
 assert(AdmissionUmdLock2Mode(0) == 2 && AdmissionUmdLock2Mode('3') == 2 && AdmissionUmdLock2Mode('x') == 2);
 { Bench b(0); b.way(1, 0); assert(touches == 1 && queries == 1 && !b.s.ProofDeferred); }          /* the switch off: as before */
 { Bench b(1); b.way(0, 1); assert(touches == 1 && queries == 1 && !b.s.ProofDeferred); }          /* never used; proof kept */
 { Bench b(1); b.s.LastUseFence = busy_until = 100; b.way(0, 1); }                                  /* its last work just ended */
 { Bench b(1); b.s.LastUseFence = busy_until = 101; b.way(1, 0); }                                  /* still running */
 { Bench b(1); b.s.LastUseFence = busy_until = 90; gpu = ~0ull; b.way(1, 0); }                      /* removed: proves nothing */
 { Bench b(1); b.d.RenderFenceAddress = NULL; b.s.LastUseFence = busy_until = 90; b.d.RenderCompletedFence = 89; b.way(1, 0);
   b.d.RenderCompletedFence = 90; b.way(0, 1); }
 { Bench b(1); b.s.Flags |= AppleAgxWin32BufferShareable; b.way(1, 0); }
 { Bench b(1); b.s.Borrowed = TRUE; b.way(1, 0); }
 { Bench b(1); b.cb.pfnLock2Cb = NULL; b.way(1, 0); }
 { Bench b(1); b.cb.pfnUnlock2Cb = NULL; b.way(1, 0); }
 /* refused: the old call maps it; four in a row and the device stops asking */
 { Bench b(1); refuse2 = 1; for (int i = 0; i < 3; ++i) b.way(1, 1); refuse2 = 0; b.way(0, 1); refuse2 = 1;
   for (int i = 0; i < 4; ++i) b.way(1, 1); refuse2 = 0; b.way(1, 0); }
 { Bench b(1); null2 = 1; assert(b.map() && b.address == data && kind == 1 && un2 == 1 && !b.s.Lock2Held && b.unmap() && un1 == 1); }
 /* the map is refused after the lock: the matching unlock, also when it fails first */
 { Bench b(1); reject_pool = true; assert(!b.map() && !kind && un2 == 1 && !un1 && !b.s.Lock2Held && !b.d.DrawTerminal); }
 { Bench b(1); reject_pool = fail_unlock = true; assert(!b.map() && b.d.DrawTerminal && b.s.Lock2Held && kind == 2); fail_unlock = false; assert(b.unmap() && !kind && un2 == 2 && !un1); }
 { Bench b(1); assert(b.map()); fail_unlock = true; assert(!b.unmap() && b.s.Mapped && b.s.Lock2Held); fail_unlock = false; assert(b.unmap() && !kind && !un1); }
 /* 2: no touch and no proof here, and the submission is told */
 for (unsigned u = 0; u < 2; ++u) { Bench b(2); unpublished = u; b.way(0, 1); assert(!touches && queries == 1 && b.s.ProofDeferred); }
 { Bench b(2); b.d.PoolPressure = 1; b.way(0, 1); assert(touches == 1 && queries == 1 && !b.s.ProofDeferred); } /* the pool was short: still pfnLock2Cb, the proof is back */
 { Bench b(2); placed_out = 1; b.way(0, 1); assert(touches == 1 && queries == 2 && !b.s.ProofDeferred); } /* known to be outside: now */
 { Bench b(2); placed_out = 1; reject_pool = true; assert(!b.map() && b.d.LastScreenError == E_OUTOFMEMORY && !kind); }
 { Bench b(2); escape_fail = true; assert(!b.map() && !b.s.ProofDeferred && !kind); }
 { Bench b(2); b.s.LastUseFence = busy_until = 101; b.way(1, 0); assert(touches == 1 && !b.s.ProofDeferred); } /* the old lock keeps the old proof */
 /* a queue has deferred work, the switch is off: every buffer, and a busy one waits for its own work only */
 { Bench b(0); b.d.Lock2Ingress = 1; b.way(0, 1); assert(!own_waits && touches == 1 && queries == 1); }
 { Bench b(0); b.d.Lock2Ingress = 1; b.s.LastUseFence = busy_until = 101; b.way(0, 1); assert(own_waits == 1 && gpu == 101); }
 { Bench b(0); b.d.Lock2Ingress = 1; b.s.Flags |= AppleAgxWin32BufferShareable; b.s.LastUseFence = busy_until = 101; b.way(0, 1); assert(own_waits == 1); }
 { Bench b(0); b.d.Lock2Ingress = 1; b.s.Borrowed = TRUE; b.way(0, 1); }
 { Bench b(0); b.d.Lock2Ingress = 1; b.d.Lock2Refused = 9; b.way(0, 1); }                          /* old refusals do not end it */
 { Bench b(0); b.d.Lock2Ingress = 1; b.s.LastUseFence = busy_until = 101; lost = 1; assert(!b.map() && !one && !two && !kind && !b.s.Transition && !b.s.Mapped); }
 { Bench b(0); b.d.Lock2Ingress = 1; refuse2 = 1; b.way(1, 1); }                                    /* another device holds it the old way */
 { Bench b(0); assert(b.map() && kind == 1); b.d.Lock2Ingress = 1; assert(b.unmap() && un1 == 1 && !un2); } /* mapped before */
 /* this device goes the old way and another one holds the shared buffer the new way */
 for (unsigned kind_of = 0; kind_of < 2; ++kind_of) { Bench b(0); if (kind_of) b.s.Borrowed = TRUE; else b.s.Flags |= AppleAgxWin32BufferShareable;
   refuse1 = 1; b.s.LastUseFence = busy_until = 101; one = two = un1 = un2 = 0;
   assert(b.map() && b.s.Lock2Held && kind == 2 && one == 1 && two == 1 && own_waits == 1 && b.unmap() && !kind && un2 == 1 && !un1); }
 { Bench b(0); refuse1 = 1; assert(!b.map() && one == 1 && !two && !kind && !b.s.Lock2Held); }        /* its own buffer: a plain failure */
 { Bench b(0); b.s.Flags |= AppleAgxWin32BufferShareable; refuse1 = refuse2 = 1; assert(!b.map() && one == 1 && two == 1 && !kind); }
 { Bench b(0); b.d.Lock2Ingress = 1; refuse2 = 1; lock2_rejects = 0; for (int i = 0; i < 1000; ++i) b.way(1, 1); assert(lock2_rejects == 4 + 7); } /* 8 to 512 */
 /* the receipt: the way chosen before the lock and the memory, whatever the lock then did */
 const auto row = [&](Bench &b, unsigned first, unsigned last) { memset(way, 0xee, sizeof(way));
  assert(b.map() && way[0] == first && way[2] == b.s.Bytes >> 10 && way[4] == 10 && way[5] == last && b.unmap()); };
 { Bench b(2); row(b, 1, 0x11); assert(way[1] == 1); b.s.LastUseFence = busy_until = 101; row(b, 0, 0x10); }  /* idle, then still running */
 { Bench b(2); refuse2 = 1; row(b, 0, 0x11); }                                                       /* refused by Windows */
 { Bench b(2); b.d.Lock2Ingress = 1; b.s.LastUseFence = busy_until = 101; row(b, 7, 0x12); }
 { Bench b(2); b.d.Lock2Ingress = 1; b.s.SystemDirect = FALSE; b.s.StagingAllocation = 0x100; row(b, 3, 0x01); }
 { Bench b(2); b.d.Lock2Ingress = 1; b.s.SystemDirect = FALSE; b.s.PrivateStaging = (BYTE *)data; row(b, 2, 0x30); assert(!one && !two); }
#ifdef APPLE_AGX_NATIVE_STAGING
 { Bench b(2); b.d.Lock2Ingress = 1; b.s.SystemDirect = FALSE; b.s.NativeStagingAddress = (BYTE *)data; row(b, 2, 0x20); assert(!one && !two); }
#endif
 puts("lock2: PASS");
}
'''


class Lock2(unittest.TestCase):
    def test_only_idle_buffers_and_always_the_matching_unlock(self):
        for native in (False, True):
            residency.DirectMapResidency.run_replay(self, BODY, native=native)

    def test_the_submission_brings_two_repairs_for_each_deferred_proof(self):
        ready = function(GPUVA.read_text(), 'native_held_ready')
        self.assertRegex(ready, r'!counted && slot->ProofDeferred\) rounds \+= ADMISSION_UMD_REHOME_ROUNDS')
        self.assertIn('attempt < 2u + rounds', ready)
        self.assertIn('rehomes < rounds', ready)
        self.assertRegex(ready, r'NativeReadyToken = q->Reserved2;\s*slot->ProofDeferred = FALSE;')

    def test_no_unlock_of_a_mapped_buffer_past_the_matching_helper(self):
        calls = re.findall(r'->pfnUnlock(2?)Cb\(', SCREEN)
        batch = function(SCREEN, 'AdmissionUmdScreenPrepareSubmissionMaps')
        self.assertEqual(sorted(calls), ['', '', '2'])  # the helper's two and the batch
        self.assertIn('if (!buffers[index]->Lock2Held) locked[legacy++]', batch)

    def test_a_transfer_unlocks_the_way_the_copy_was_locked(self):
        transfer = function(GPUVA.read_text(), 'transfer_slot')
        self.assertIn('bool two=slot->Mapped && slot->Lock2Held;', transfer)  # a map of the application, borrowed
        self.assertIn('staging_lock(device,slot,AgxWaitLockTransfer,&lock,&two)', transfer)
        self.assertIn('AdmissionUmdScreenUnlock(device,slot->StagingAllocation,two)', transfer)
        self.assertIn('slot->Mapped=TRUE;slot->Lock2Held=two;', transfer)
        self.assertRegex(transfer, r'slot->Mapped=FALSE;[^\n]*slot->Lock2Held=FALSE;')
        self.assertNotRegex(GPUVA.read_text(), r'->pfnUnlock2?Cb\(')

    def test_only_a_d3d12_device_reads_the_switch(self):
        root = GPUVA.parents[3]
        owner = (root / 'mesa/winsys/agx_d3d12_windows.cpp').read_text()
        self.assertRegex(owner, r'''Lock2Mode = AdmissionUmdLock2Mode\(\s*GetEnvironmentVariableA\("APPLE_AGX_D3D12_LOCK2", '''
                                r'''lock2, sizeof\(lock2\)\) == 1 \? lock2\[0\] : '\\0'\);''')
        sets = [p.name for p in root.rglob('*.c*') if re.search(r'Lock2Mode\s*=[^=]', p.read_text(errors='replace'))]
        self.assertEqual(sets, ['agx_d3d12_windows.cpp'])  # native D3D11, and so dwm, keeps the old lock

    def test_deferred_work_is_told_under_the_owners_lock(self):
        text = (GPUVA.parents[3] / 'mesa/winsys/agx_d3d12_windows.cpp').read_text()
        body = text[text.index('void AgxD3d12OwnerDeferredWork('):]
        body = body[:body.index('\n}\n')]
        self.assertLess(body.index('OwnerLock lock(owner);'), body.index('InterlockedExchange(&owner->Runtime.Lock2Ingress, 1)'))


if __name__ == '__main__':
    unittest.main()
