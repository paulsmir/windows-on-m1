"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A refused GPU VA map or CPU map marked the whole backend Failed at once, so a
short memory peak removed the device of a program that only created or mapped
one buffer. Runs the winsys' own code:
- a refusal that ends within the attempts costs nothing;
- a lasting refusal of a bind fails that creation alone and gives the Windows
  buffer back; an uncertain page table still stops the backend;
- a lasting refusal of a CPU map stops the backend, except for a caller that
  can go on without the map (AgxWin32AsahiTryMap);
- a refusal that took more than a second (a busy copy waits in the kernel) is
  not repeated, and neither is one after a backend fault.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_g4_shadow_pools import BO, function

# For tests that compile native_map with a map that is refused for good.
NO_RETRY = r'''
static int pressure_retry(AGX_WIN32_ASAHI_BACKEND *b,unsigned a,int64_t t) {(void)b;(void)a;(void)t;return 0;}
static int64_t os_time_get_nano(void) {return 0;}
#define AgxWin32PerfNote(text) ((void)0)
'''

PROGRAM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define APPLE_AGX_GPUVA_WINSYS 1
#define AGX_WIN32_BO_GPU_ONLY (1u << 29)
#define AGX_WIN32_BO_SHADOW (1u << 30)
#define AGX_WIN32_PRESSURE_ATTEMPTS 6u
#define AgxWin32PerfNote(text) ((void)0)
#define AGX_WIN32_ASAHI_FAIL(b, site) ((b)->Failed = (int)(site))
enum { AppleAgxWin32BufferCpuWrite = 1, AgxWin32NativeBoSuccess = 0, AgxWin32NativeDeviceSuccess = 0 };
static void (*AgxWin32GpuOnlyMapHook)(unsigned,unsigned);
typedef struct { int Bound; uint64_t Allocation; } AGX_WIN32_GPUVA_BO;
typedef struct { int Terminal; } AGX_WIN32_GPUVA_SPACE;
typedef struct { void *PrivateMap; uint64_t Bytes; } AGX_WIN32_ASAHI_CPU_STORAGE;
typedef struct { int Failed, Closing; void *Owner, *UnpublishedBo;
  struct { int (*CpuStorage)(void *,const void *,uint64_t,AGX_WIN32_ASAHI_CPU_STORAGE *); } Ops;
  struct { void *Screen; } Buffers; AGX_WIN32_GPUVA_SPACE Gpuva; } AGX_WIN32_ASAHI_BACKEND;
typedef struct { void *CpuAddress; uint64_t ConstructionSerial;
  struct { struct { uint64_t Token; } Transport; } Buffer; } AGX_WIN32_NATIVE_BO;
struct agx_device { void *windows_private; };
struct agx_bo { int refcnt; void *_map; unsigned flags,handle; size_t size; };
struct windows_bo { struct agx_bo Base; AGX_WIN32_NATIVE_BO Backing; AGX_WIN32_ASAHI_BACKEND *Backend;
  AGX_WIN32_GPUVA_BO Gpuva; void *Shadow; int Virtual, Spare; struct windows_bo *NextUnpublished; };
static int64_t now, slow; static unsigned tries, refuse, destroyed, cached;
static int terminal;
static char storage[64];
static int64_t os_time_get_nano(void) { return now; }
static void os_time_sleep(int64_t us) { now += us * 1000; }
static unsigned cache_reclaim(AGX_WIN32_ASAHI_BACKEND *b) { (void)b; return cached ? cached-- : 0u; }
static unsigned code_spares_drop(AGX_WIN32_ASAHI_BACKEND *b) { (void)b; return 0; }
static void *shadow_alloc(size_t n) { return malloc(n); }
static unsigned cache_in_flight(AGX_WIN32_ASAHI_BACKEND *b, struct windows_bo *bo) { (void)b; (void)bo; return 0; }
static uint64_t AgxWin32GpuvaHoldingFence(const void *s, uint64_t a) { (void)s; (void)a; return 0; }
static int AgxWin32GpuvaRetire(void *s, uint64_t f) { (void)s; (void)f; return 1; }
static int AgxWin32GpuvaBind(AGX_WIN32_GPUVA_SPACE *space, AGX_WIN32_GPUVA_BO *bo, uint64_t token,
                             uint64_t bytes, int low, unsigned protection) {
  (void)token; (void)bytes; (void)low; (void)protection; now += slow;
  if (tries++ < refuse) { if (terminal) space->Terminal = 1; return 0; }
  bo->Bound = 1; return 1;
}
static int AgxWin32NativeDeviceDestroyBo(void *d, AGX_WIN32_NATIVE_BO *bo) { (void)d; (void)bo; ++destroyed; return 0; }
static int AgxWin32NativeBoMap(void *screen, AGX_WIN32_NATIVE_BO *bo, unsigned access, void **address) {
  (void)screen; (void)access; now += slow;
  if (tries++ < refuse) return 1;
  *address = bo->CpuAddress = storage; return 0;
}
@@FUNCTIONS@@
static AGX_WIN32_ASAHI_BACKEND b;
static struct agx_device device = {&b};
static struct windows_bo *fresh(unsigned refusals) {
  struct windows_bo *bo = calloc(1, sizeof(*bo));
  b = (AGX_WIN32_ASAHI_BACKEND){0}; tries = destroyed = cached = 0; terminal = 0; slow = 0; refuse = refusals;
  bo->Backend = &b; bo->Base.refcnt = 1; bo->Base.size = 64; return bo;
}
int main(void) {
  struct windows_bo *bo = fresh(4);
  assert(gpuva_bind_pressure(&b, bo, 64, 0, 0) && bo->Gpuva.Bound && tries == 5 && !b.Failed); free(bo);
  int64_t start = now; bo = fresh(2); cached = 9;     /* released memory: no sleep */
  assert(gpuva_bind_pressure(&b, bo, 64, 0, 0) && now == start); free(bo);
  start = now; bo = fresh(~0u);
  assert(!gpuva_bind_pressure(&b, bo, 64, 0, 0) && tries == 7 && now - start < 200000000);
  bind_refused(&b, bo); assert(destroyed == 1 && !b.Failed && !b.UnpublishedBo);
  bo = fresh(~0u); terminal = 1;
  assert(!gpuva_bind_pressure(&b, bo, 64, 0, 0) && tries == 1);
  bind_refused(&b, bo); assert(!destroyed && b.Failed && b.UnpublishedBo == bo); free(bo);
  bo = fresh(5); native_map(&device, &bo->Base, NULL);
  assert(bo->Base._map == storage && !b.Failed); free(bo);
  bo = fresh(~0u); native_map(&device, &bo->Base, NULL);
  assert(!bo->Base._map && b.Failed && tries == 7); free(bo);
  bo = fresh(~0u); assert(!AgxWin32AsahiTryMap(&device, &bo->Base) && !b.Failed);
  refuse = 0; assert(AgxWin32AsahiTryMap(&device, &bo->Base) == storage); free(bo);
  bo = fresh(~0u); slow = 3000000000ll; native_map(&device, &bo->Base, NULL);
  assert(b.Failed && tries == 1); free(bo);
  /* a spare is not worth a wait: one try, no fault */
  start = now; bo = fresh(~0u); bo->Spare = 1; assert(!gpuva_bind_pressure(&b, bo, 64, 0, 0) && tries == 1);
  assert(!AgxWin32AsahiTryMap(&device, &bo->Base) && tries == 2 && now == start && !b.Failed); free(bo);
  bo = fresh(~0u); b.Failed = 1; assert(!gpuva_bind_pressure(&b, bo, 64, 0, 0) && tries == 1); free(bo);
  puts("PASS"); return 0;
}
'''


class MapPressure(unittest.TestCase):
    def test_a_short_memory_peak_costs_no_device(self):
        text = BO.read_text()
        names = ('pressure_retry', 'gpuva_bind_pressure', 'keep_unpublished', 'bind_refused', 'map_native',
                 'native_map', 'AgxWin32AsahiTryMap')
        with tempfile.TemporaryDirectory() as tmp:
            source, binary = Path(tmp) / 'map.c', Path(tmp) / 'map'
            source.write_text(PROGRAM.replace('@@FUNCTIONS@@', '\n'.join(function(text, n) for n in names)))
            built = subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                                    '-Wno-unused-function', '-fsanitize=address,undefined',
                                    str(source), '-o', str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == '__main__':
    unittest.main()
