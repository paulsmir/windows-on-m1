"""The kernel arenas a process gets for present and GDI jobs.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The GDI arena is larger than the present arena and is made by the same
function: a size, extent or kernel set of the one used for the other would let
a job write its stream into foreign pages or run foreign code. A mapping that
fails half way must leave the leaf before its pages return to the pool. The
production function runs here on the production pool and installers; only the
page tables are a model.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

from test_g4_submit_virtual_replay import ROOT, SOURCE, function_body

SHARED = ROOT / "drivers/apple-agx/shared"

SHIM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "apple_agx_g3_private_storage.h"
#include "apple_agx_present_job.h"
#include "apple_agx_gdi_job.h"
#include "apple_agx_gdi_kernels.generated.h"
typedef int NTSTATUS; typedef unsigned ULONG, UINT; typedef unsigned char BOOLEAN, *PUCHAR;
#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011)
#define STATUS_INVALID_ADDRESS ((NTSTATUS)0xC0000141)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009A)
#define STATUS_INVALID_IMAGE_FORMAT ((NTSTATUS)0xC000007B)
#define STATUS_DEVICE_HARDWARE_ERROR ((NTSTATUS)0xC0000185)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define KeMemoryBarrier() ((void)0)
#define PAGES (APPLE_AGX_G3_PRIVATE_VA_BYTES / 0x4000u)
typedef struct { void *CpuAddress; unsigned long long GuestIpaAddress; } ADMISSION_BACKEND_MEMORY_VIEW;
typedef struct { void *Adapter; APPLE_AGX_G3_PRIVATE_POOL PrivatePool; } STATE;
typedef struct {
  STATE *State; unsigned long long PrivateVa; int Poisoned, CpuOnlyMappings;
  struct { int Uncertain, JobInFlight; unsigned long long ProcessId; } Graph;
  APPLE_AGX_G3_PRIVATE_EXTENT PresentArena, GdiArena;
} ADMISSION_G3_PROCESS;
#define ADMISSION_G3_POISON(p, f) ((p)->Poisoned = 1)
static unsigned char memory[APPLE_AGX_G3_PRIVATE_UNITS * APPLE_AGX_G3_PRIVATE_UNIT];
static unsigned long long leaf[PAGES]; /* backing offset + 1, 0: not mapped */
static int map_budget = 1 << 30;
static NTSTATUS AdmissionMemoryRuntimePrivateView(void *a, ADMISSION_BACKEND_MEMORY_VIEW *v) {
  (void)a; v->CpuAddress = memory; v->GuestIpaAddress = 0; return STATUS_SUCCESS;
}
static NTSTATUS AdmissionG3PrivateTables(ADMISSION_G3_PROCESS *p, ADMISSION_BACKEND_MEMORY_VIEW *v,
    UINT *predicate, APPLE_AGX_G3_PRIVATE_POOL_STATS *s) {
  (void)p; (void)v; (void)predicate; (void)s; return STATUS_SUCCESS;
}
static BOOLEAN AdmissionG3PrivateMapExtent(ADMISSION_G3_PROCESS *p, ADMISSION_BACKEND_MEMORY_VIEW *v,
    const APPLE_AGX_G3_PRIVATE_EXTENT *e, BOOLEAN publish) {
  unsigned o; (void)p; (void)v;
  for (o = 0; o < e->Bytes; o += 0x4000u) {
    if (publish && !map_budget--) return FALSE;
    assert(!publish || !leaf[(e->VaOffset + o) >> 14]);
    leaf[(e->VaOffset + o) >> 14] = publish ? e->Offset + o + 1ULL : 0ULL;
  }
  return TRUE;
}
static unsigned mapped(void) { unsigned i, n = 0; for (i = 0; i < PAGES; ++i) n += leaf[i] != 0; return n; }
'''

CASES = r'''
static STATE state;
int main(void) {
  static ADMISSION_G3_PROCESS p, q;
  APPLE_AGX_G3_PRIVATE_POOL_STATS s;
  APPLE_AGX_G3_PRIVATE_EXTENT kept;
  UINT why; unsigned k;
  memset(memory, 0xcc, sizeof(memory));
  p.State = q.State = &state; p.Graph.ProcessId = 7; q.Graph.ProcessId = 8;
  p.PrivateVa = q.PrivateVa = APPLE_AGX_G4_USC_EXECUTION_BASE;
  /* never beside a running job, and never for a process without GPU leaves */
  p.Graph.JobInFlight = 1;
  assert(AdmissionG3KernelArenaEnsure(&p, TRUE, &why) == STATUS_DEVICE_BUSY && why == 10);
  p.Graph.JobInFlight = 0; p.CpuOnlyMappings = 1;
  assert(AdmissionG3KernelArenaEnsure(&p, TRUE, &why) == STATUS_DEVICE_BUSY && why == 10);
  p.CpuOnlyMappings = 0;
  assert(!p.GdiArena.Generation && !mapped());
  /* a failure at every page: nothing stays mapped or allocated */
  for (k = 0; k < APPLE_AGX_GDI_ARENA_BYTES / 0x4000u; ++k) {
    map_budget = (int)k;
    assert(!NT_SUCCESS(AdmissionG3KernelArenaEnsure(&p, TRUE, &why)) && why == 14);
    AppleAgxG3PrivatePoolStats(&state.PrivatePool, 7, &s);
    assert(!p.GdiArena.Generation && !mapped() && !s.OwnerUnits && !p.Poisoned);
  }
  map_budget = 1 << 30;
  assert(!AdmissionG3KernelArenaEnsure(&p, FALSE, &why) && !p.GdiArena.Generation);
  assert(p.PresentArena.Bytes == APPLE_AGX_PRESENT_ARENA_BYTES);
  assert(!AdmissionG3KernelArenaEnsure(&p, TRUE, &why));
  assert(p.GdiArena.Bytes == APPLE_AGX_GDI_ARENA_BYTES &&
         !((p.PrivateVa + p.GdiArena.VaOffset) & 0xffff));
  assert(mapped() == (APPLE_AGX_GDI_ARENA_BYTES + APPLE_AGX_PRESENT_ARENA_BYTES) / 0x4000u);
  for (k = 0; k < APPLE_AGX_GDI_ARENA_BYTES; k += 0x4000u)
    assert(leaf[(p.GdiArena.VaOffset + k) >> 14] == p.GdiArena.Offset + k + 1ULL);
  for (k = 0; k < AppleAgxGdiKernelCount; ++k)
    assert(!memcmp(memory + p.GdiArena.Offset + k * APPLE_AGX_GDI_KERNEL_SLOT_BYTES,
                   AppleAgxGdiKernels[k]->Binary, AppleAgxGdiKernels[k]->BinaryBytes));
  assert(!memcmp(memory + p.PresentArena.Offset + APPLE_AGX_PRESENT_COPY_OFFSET,
                 AppleAgxPresentCopy.Binary, AppleAgxPresentCopy.BinaryBytes));
  for (k = APPLE_AGX_GDI_STREAM_OFFSET; k < APPLE_AGX_GDI_ARENA_BYTES; ++k)
    assert(!memory[p.GdiArena.Offset + k]); /* no bytes of an earlier owner */
  /* once per process */
  kept = p.GdiArena;
  assert(!AdmissionG3KernelArenaEnsure(&p, TRUE, &why) && !memcmp(&kept, &p.GdiArena, sizeof(kept)));
  /* a full pool refuses and changes nothing */
  while (AppleAgxG3PrivateAllocate(&state.PrivatePool, 100 + k, 0x40000u, &kept)) ++k;
  assert(AdmissionG3KernelArenaEnsure(&q, TRUE, &why) == STATUS_INSUFFICIENT_RESOURCES && why == 12);
  assert(!q.GdiArena.Generation);
  puts("gdi arena: PASS");
  return 0;
}
'''


class GdiArena(unittest.TestCase):
    def test_present_and_gdi_arenas(self):
        with tempfile.TemporaryDirectory(prefix="gdi-arena-") as tmp:
            source, binary = Path(tmp) / "case.c", Path(tmp) / "case"
            production = SOURCE.read_text()
            source.write_text(SHIM + "\n".join(function_body(production, name) for name in (
                "AdmissionG3PrivateFreeExtent", "AdmissionG3KernelArenaEnsure")) + CASES)
            built = subprocess.run(
                [os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-Wno-unused-function", "-fsanitize=address,undefined",
                 "-I", str(SHARED / "include"), str(source),
                 str(SHARED / "src/apple_agx_present_job.c"),
                 str(SHARED / "src/apple_agx_gdi_job.c"),
                 str(SHARED / "src/apple_agx_cdm.c"), "-o", str(binary)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
