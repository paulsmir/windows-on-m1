"""EXP3286 (o3311): a game with 4096 live buffers got no more and lost its device.

umd_slot_table.h against a plain model: far more buffers than any fixed table, each found by token and by
native BO at an address that never changes, released slots reused, no memory refuses only the new buffer,
and loops without the lock see complete slots while other threads create and release."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from test_umd_persistent_residency import BODY, function
from umd_slot_mock import slot_table

ROOT = Path(__file__).resolve().parents[1]
UMD = ROOT / 'drivers/apple-agx/render-admission/umd/src'
TYPES = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
typedef unsigned UINT; typedef int LONG, BOOL; typedef uint64_t APPLE_AGX_U64;
typedef uintptr_t ULONG_PTR; typedef size_t SIZE_T;
#define TRUE 1
#define FALSE 0
#define ZeroMemory(p, n) memset((void *)(p), 0, (n))
#define CopyMemory memcpy
#define __inline inline
typedef struct { UINT NextFree, NextByToken, NextByNative; APPLE_AGX_U64 Token; BOOL Active;
  const void *NativeBo; unsigned char Rest[@@REST@@]; } ADMISSION_UMD_SCREEN_BUFFER;
'''
MODEL = r'''
typedef ADMISSION_UMD_SLOT_TABLE T; typedef ADMISSION_UMD_SCREEN_BUFFER S;
static T t;
static APPLE_AGX_U64 next_token;
static S *create(void) {
  S *s = AdmissionUmdSlotPeek(&t);
  if (!s) return NULL;
  assert(!s->Active && AdmissionUmdSlotPeek(&t) == s);
  AdmissionUmdSlotTake(&t, s, ++next_token);
  assert(s->Active && s->Token == next_token && !s->NativeBo && !s->Rest[0]);
  return s;
}
static unsigned rng = 7u;
static unsigned rnd(void) { rng = rng * 1103515245u + 12345u; return (rng >> 16) & 0x7fffu; }
static void many(unsigned count) {
  std::vector<S *> at(count); const APPLE_AGX_U64 base = next_token;
  for (unsigned i = 0; i < count; ++i) {
    at[i] = create(); assert(at[i]); at[i]->Rest[0] = 1;
    AdmissionUmdSlotSetNative(&t, at[i], (void *)(uintptr_t)(0x1000u + 0x340u * i));
  }
  assert(t.Live == count && AdmissionUmdSlotCount(&t) >= count && t.Created == next_token);
  for (unsigned i = 0; i < count; ++i) {
    assert(AdmissionUmdSlotFind(&t, base + 1u + i) == at[i]);
    assert(AdmissionUmdSlotFindNative(&t, (void *)(uintptr_t)(0x1000u + 0x340u * i)) == at[i]);
    assert(&t[AdmissionUmdSlotIndexOf(&t, at[i])] == at[i]);
  }
  const UINT peak = AdmissionUmdSlotCount(&t);
  for (unsigned i = 0; i < count; i += 3) AdmissionUmdSlotRelease(&t, at[i]);
  for (unsigned i = 0; i < count; i += 3) { assert(!AdmissionUmdSlotFind(&t, base + 1u + i));
    assert(!AdmissionUmdSlotFindNative(&t, (void *)(uintptr_t)(0x1000u + 0x340u * i))); }
  for (unsigned i = 0; i < count; i += 3) { at[i] = create(); assert(at[i]); }
  assert(AdmissionUmdSlotCount(&t) == peak); /* released slots are used first */
  unsigned active = 0;
  for (UINT i = 0; i < AdmissionUmdSlotCount(&t); ++i) active += t[i].Active != 0;
  assert(active == count && t.Live == count);
  /* chains stay short: work per lookup does not grow with the table */
  const UINT buckets = t.ByToken.Grown ? t.ByToken.Mask + 1u : ADMISSION_UMD_SLOT_BUCKETS;
  assert(buckets >= count);
  for (unsigned i = 0; i < count; ++i) AdmissionUmdSlotRelease(&t, at[i]);
  assert(!t.Live);
}
static void random_model(void) {
  std::vector<S *> live; std::vector<APPLE_AGX_U64> token; std::vector<const void *> bo;
  for (unsigned step = 0; step < 300000u; ++step) {
    const unsigned op = rnd() % 6u; const size_t i = live.empty() ? 0 : (rnd() * 32768u + rnd()) % live.size();
    if (op < 2 || live.empty()) {
      if (live.size() < 3000) { live.push_back(create()); token.push_back(next_token); bo.push_back(NULL); }
    } else if (op == 2) {
      AdmissionUmdSlotRelease(&t, live[i]);
      assert(!AdmissionUmdSlotFind(&t, token[i]) && !AdmissionUmdSlotFindNative(&t, bo[i]));
      live[i] = live.back(); token[i] = token.back(); bo[i] = bo.back();
      live.pop_back(); token.pop_back(); bo.pop_back();
    } else if (op == 3) {
      const void *key = rnd() & 1 ? NULL : (void *)(uintptr_t)(0x10000u + 64u * step);
      AdmissionUmdSlotSetNative(&t, live[i], key);
      if (bo[i]) assert(!AdmissionUmdSlotFindNative(&t, bo[i]));
      bo[i] = key;
    } else {
      assert(AdmissionUmdSlotFind(&t, token[i]) == live[i]);
      assert(AdmissionUmdSlotFindNative(&t, bo[i]) == (bo[i] ? live[i] : NULL));
    }
    assert(t.Live == live.size());
  }
  assert(!AdmissionUmdSlotFind(&t, 0) && !AdmissionUmdSlotFind(&t, next_token + 1u));
  for (S *s : live) AdmissionUmdSlotRelease(&t, s);
}
static void no_memory(void) {
  std::vector<S *> at;
  SlotHeapRefuse = 1; assert(!create()); assert(!t.Live && !AdmissionUmdSlotCount(&t));
  SlotHeapRefuse = 0;
  for (unsigned i = 0; i < ADMISSION_UMD_SLOT_CHUNK; ++i) at.push_back(create());
  SlotHeapRefuse = 1;
  assert(!create() && t.Live == ADMISSION_UMD_SLOT_CHUNK);
  AdmissionUmdSlotRelease(&t, at[5]); at[5] = create(); assert(at[5]);   /* a released slot needs none */
  SlotHeapRefuse = 0; at.push_back(create()); assert(at.back());
  SlotHeapRefuse = 1;                          /* no larger hash table: longer chains, all found */
  while (at.size() < 2u * ADMISSION_UMD_SLOT_CHUNK) { at.push_back(create()); assert(at.back()); }
  for (S *s : at) assert(AdmissionUmdSlotFind(&t, s->Token) == s);
  /* the table grows later, with free slots in it */
  for (unsigned i = 10; i < 20; ++i) AdmissionUmdSlotRelease(&t, at[i]);
  SlotHeapRefuse = 0; for (unsigned i = 10; i < 20; ++i) at[i] = create();
  assert(t.ByToken.Grown); SlotHeapRefuse = 1;
  for (S *s : at) assert(AdmissionUmdSlotFind(&t, s->Token) == s);
  for (unsigned i = 10; i < 20; ++i) AdmissionUmdSlotRelease(&t, at[i]);
  assert(!AdmissionUmdSlotFind(&t, next_token + 1u)); for (unsigned i = 10; i < 20; ++i) at[i] = create();
  ADMISSION_UMD_SLOT_LIST *held = &t.Held;
  assert(!AdmissionUmdSlotListReserve(held, 1u) && !held->Capacity);
  SlotHeapRefuse = 0; assert(AdmissionUmdSlotListReserve(held, 256u));
  for (UINT i = 0; i < 256u; ++i) held->Items[held->Count++] = i * 7u;
  SlotHeapRefuse = 1; assert(!AdmissionUmdSlotListReserve(held, 257u) && held->Items[255] == 255u * 7u);
  SlotHeapRefuse = 0; assert(AdmissionUmdSlotListReserve(held, 5000u) && held->Capacity >= 5000u);
  for (UINT i = 0; i < 256u; ++i) assert(held->Items[i] == i * 7u);
  assert(AdmissionUmdSlotListReserve(&t.RingPending, 1u));
  for (S *s : at) AdmissionUmdSlotRelease(&t, s);
}
int main(void) {
  many(4097u); many(100000u); assert(AdmissionUmdSlotCount(&t) == 100000u);
  AdmissionUmdSlotTableFree(&t); assert(!SlotHeapLive && !AdmissionUmdSlotCount(&t));
  no_memory(); AdmissionUmdSlotTableFree(&t); assert(!SlotHeapLive);
  random_model(); AdmissionUmdSlotTableFree(&t); assert(!SlotHeapLive);
  puts("PASS"); return 0;
}
'''
THREADS = r'''
static ADMISSION_UMD_SLOT_TABLE t;
static pthread_rwlock_t lock = PTHREAD_RWLOCK_INITIALIZER;
static APPLE_AGX_U64 next_token; static int stop;
static void *worker(void *) {
  std::vector<APPLE_AGX_U64> mine;
  for (unsigned step = 0; step < 6000u; ++step) {
    if (step % 3u < 2u) {
      pthread_rwlock_wrlock(&lock);
      ADMISSION_UMD_SCREEN_BUFFER *s = AdmissionUmdSlotPeek(&t); assert(s);
      AdmissionUmdSlotTake(&t, s, ++next_token); mine.push_back(next_token);
      AdmissionUmdSlotSetNative(&t, s, (void *)(uintptr_t)(next_token * 64u));
      pthread_rwlock_unlock(&lock);
    } else {
      pthread_rwlock_rdlock(&lock);
      ADMISSION_UMD_SCREEN_BUFFER *s = AdmissionUmdSlotFind(&t, mine[step % mine.size()]);
      assert(s && AdmissionUmdSlotFindNative(&t, (void *)(uintptr_t)(s->Token * 64u)) == s);
      pthread_rwlock_unlock(&lock);
      pthread_rwlock_wrlock(&lock);
      AdmissionUmdSlotRelease(&t, AdmissionUmdSlotFind(&t, mine.back())); mine.pop_back();
      pthread_rwlock_unlock(&lock);
    }
  }
  pthread_rwlock_wrlock(&lock);
  for (APPLE_AGX_U64 token : mine) AdmissionUmdSlotRelease(&t, AdmissionUmdSlotFind(&t, token));
  pthread_rwlock_unlock(&lock);
  return NULL;
}
/* every counted slot has its memory, without the lock */
static void *reader(void *) {
  while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) {
    const UINT count = AdmissionUmdSlotCount(&t);
    if (count) assert(t.Chunk[(count - 1u) / ADMISSION_UMD_SLOT_CHUNK]);
  }
  return NULL;
}
int main(void) {
  pthread_t w[4], r;
  pthread_create(&r, NULL, reader, NULL);
  for (auto &h : w) pthread_create(&h, NULL, worker, NULL);
  for (auto &h : w) pthread_join(h, NULL);
  __atomic_store_n(&stop, 1, __ATOMIC_RELAXED); pthread_join(r, NULL);
  assert(!t.Live && AdmissionUmdSlotCount(&t) > 4096u); AdmissionUmdSlotTableFree(&t);
  assert(!SlotHeapLive); puts("PASS"); return 0;
}
'''

TABLE_TYPES = r'''
typedef int LONG; typedef uint64_t APPLE_AGX_U64; typedef uintptr_t ULONG_PTR;
#define CopyMemory memcpy
#define __inline inline
'''
SUBMIT = r'''
int main() {
  enum { N = 5000 }; CB cb = {mk, ev};
  ADMISSION_UMD_DEVICE &d = *(ADMISSION_UMD_DEVICE *)calloc(1, sizeof(ADMISSION_UMD_DEVICE));
  d.Magic = ADMISSION_UMD_DEVICE_MAGIC; d.PagingQueue = (HANDLE)1; d.KernelCallbacks = &cb; d.SubmissionWindow = 2;
  for (unsigned i = 1; i <= N; ++i) {
    SLOT *s = AdmissionUmdSlotPeek(&d.ScreenBuffers); assert(s); AdmissionUmdSlotTake(&d.ScreenBuffers, s, i);
    s->KernelAllocation = 0x10000u + i; s->StagingAllocation = 0x20000u + i; s->CanonicalGpuVa = i * 65536ull; s->Bytes = 65536; }
  const uint64_t first[] = {4999, 3, 1025, 2}, second[] = {3, 4097}; uint64_t fence = 0;
  auto held = [&](const uint64_t *t, unsigned n) {
    assert(HELD_COUNT(&d) == n);
    for (unsigned i = 0; i < n; ++i) assert(HELD_SLOT(&d, i)->Token == t[i] && HELD_SLOT(&d, i)->CopyHeld);
    unsigned all = 0; for (UINT i = 0; i < ADMISSION_UMD_SCREEN_BUFFER_SCAN(&d); ++i) all += d.ScreenBuffers[i].CopyHeld != 0;
    assert(all == n); };
  assert(make_resident(&d, first, 4, &fence) == 2 && fence == 7 && made_handles == 4); held(first, 4);
  for (uint64_t t : first) assert(find_slot(&d, t)->Resident && find_slot(&d, t)->SubmissionHolds == 1);
  assert(!find_slot(&d, 4)->Resident);
  assert(!make_resident(&d, second, 2, &fence)); /* the first is still being built */
  for (UINT i = 0; i < HELD_COUNT(&d); ++i) HELD_SLOT(&d, i)->CopyHeld = FALSE; /* submitted, in flight */
  assert(make_resident(&d, second, 2, &fence) == 2 && made_handles == 5); held(second, 2);
  assert(find_slot(&d, 3)->SubmissionHolds == 2);
  release_copies(&d, first, 4); release_copies(&d, second, 2);
  for (UINT i = 0; i < ADMISSION_UMD_SCREEN_BUFFER_SCAN(&d); ++i) assert(!d.ScreenBuffers[i].CopyHeld && !d.ScreenBuffers[i].SubmissionHolds);
  /* no memory for the list: refused before a hold is taken */
  uint64_t all[300]; for (unsigned i = 0; i < 300; ++i) all[i] = i + 1u;
  SlotHeapRefuse = 1; assert(!make_resident(&d, all, 300, &fence) && d.GpuvaFailure == E_OUTOFMEMORY && !find_slot(&d, 1)->SubmissionHolds);
  SlotHeapRefuse = 0; assert(make_resident(&d, all, 300, &fence) == 2); held(all, 300);
  puts("PASS"); return 0;
}
'''


class SlotTable(unittest.TestCase):
    def run_program(self, body, sanitizer):
        self.run_code(TYPES.replace('@@REST@@', '32') + slot_table() + body, sanitizer)

    def run_code(self, code, sanitizer):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 't.cpp'; exe = Path(tmp) / 't'
            src.write_text(code)
            built = subprocess.run([os.environ.get('CC', 'clang'), '-std=c++17', '-O1', '-Wall', '-Werror',
                                    '-Wno-unused-function', '-fsanitize=' + sanitizer, '-fno-sanitize-recover=all',
                                    '-include', str(ROOT / 'tests/d3d12_wait_disabled_fixture.h'), '-I', str(UMD.parent / 'include'),
                                    str(src), '-lc++', '-o', str(exe)], text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], text=True, capture_output=True, timeout=100)
            self.assertEqual((ran.returncode, ran.stdout), (0, 'PASS\n'), ran.stderr[-3000:])

    def test_model(self):
        self.run_program(MODEL, 'address,undefined')

    def test_parallel_create_and_release(self):
        self.run_program(THREADS, 'thread')

    def test_submissions_beyond_4096_buffers(self):
        """Production make_resident and release_copies on the real table: two overlapping submissions among
        5000 buffers. A held list that names other slots than the submission's would skip a transfer or a
        residency reference, or keep a buffer held for good."""
        text = (UMD / 'umd_gpuva_windows.c').read_text()
        head = BODY[:BODY.index('@@FUNCS@@')]
        head = head.replace('#include "umd_slot_array.h"\n', TABLE_TYPES + slot_table() +
                            re.search(r'(?m)^#define HELD_COUNT.*\n#define HELD_SLOT.*\\\n.*\n', text).group(0))
        head = head.replace('struct SLOT { uint64_t Token;',
                            'struct SLOT { UINT NextFree,NextByToken,NextByNative; uint64_t Token;')
        head = head.replace('void*NativeBo;', 'const void*NativeBo;')
        head, changed = re.subn(r'ADMISSION_UMD_SLOT_ARRAY<SLOT,16> ScreenBuffers', 'ADMISSION_UMD_SLOT_TABLE ScreenBuffers', head)
        self.assertEqual(changed, 1)
        head = head.replace('#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) ADMISSION_UMD_SCREEN_BUFFER_LIMIT',
                            '#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) AdmissionUmdSlotCount(&(d)->ScreenBuffers)')
        funcs = '\n'.join(function(text, n) for n in (
            'watch_slots', 'find_slot', 'release_copies', 'allocation_handle', 'translate_handles',
            'trim_residency_with', 'trim_residency', 'residency_request', 'make_resident'))
        self.run_code(head + funcs + SUBMIT, 'address,undefined')

    def test_a_slot_is_activated_and_cleared_only_by_the_table(self):
        """A slot set active or cleared by hand is in no index: never found again, or a broken chain."""
        screen = (UMD / 'umd_win32_screen.c').read_text()
        # a lookup in a declaration runs before the lock, while another thread may free the hash table
        self.assertIsNone(re.search(r'\*buffer\s*=\s*AdmissionUmdScreenFind\(device', screen))
        for name in ('umd_win32_screen.c', 'umd_gpuva_windows.c', 'umd_asahi_owner.c', 'umd_draw_composer.c'):
            text = (UMD / name).read_text()
            text = re.sub(r'(?s)HRESULT AdmissionUmdScreenSignalFenceTagged\(.*?\n}\n', '', text)  # fence slots
            self.assertIsNone(re.search(r'(?:slot|buffer|b)->Active\s*=[^=]', text), name)
            self.assertIsNone(re.search(r'ZeroMemory\(\s*(?:slot|buffer|b)\s*,', text), name)
            self.assertIsNone(re.search(r'->NativeBo\s*=[^=]', text), name)


if __name__ == '__main__':
    unittest.main()
