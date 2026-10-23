"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP1915: CPU-visible canonical BOs can fall back to scattered 4 KiB system
pages, which the native 16 KiB UAT cannot publish. Default class allocations
must use the CPU-invisible canonical/staging path at every size. Explicit
experimental opt-in retains C75/T6b's class-bounded direct path.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from g3_vidmm_replay import body

ROOT = Path(__file__).resolve().parents[1]


class SystemDirectLimit(unittest.TestCase):
    def test_default_native_placement_and_explicit_direct_opt_in(self):
        screen = (ROOT/'drivers/apple-agx/render-admission/umd/src/umd_win32_screen.c').read_text()
        decision = re.search(r'  systemDirect = ([^;]+);', screen).group(1)
        name = 'AdmissionUmdScreenSystemDirectEnabled'
        helper = body(screen, name) if name in screen else ''
        local = screen.split('  if (!systemDirect) {', 1)[1].split('}', 1)[0]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef int BOOL;
typedef unsigned DWORD;
#define ADMISSION_WIN32_ALLOCATION_VERSION_LOCAL 2u
#define ADMISSION_WIN32_ALLOCATION_GPU_LOCAL 0x100u
static const char *environment;
static DWORD GetEnvironmentVariableA(const char *name, char *out, DWORD size) {
  assert(!strcmp(name, "APPLE_AGX_EXPERIMENTAL_SYSTEM_DIRECT"));
  if (!environment) return 0;
  unsigned length = (unsigned)strlen(environment);
  if (length >= size) return length + 1;
  memcpy(out, environment, length + 1);
  return length;
}
@@HELPER@@
struct Class { uint64_t MaximumBytes; };
static int direct(uint64_t Bytes, int BorrowedStaging, const struct Class *classInfo) {
  struct { unsigned Version; struct { unsigned Type, CpuVisible; } Allocation; }
    description = {1u, {2u, 1u}};
  int systemDirect = @@DECISION@@;
  if (!systemDirect) { @@LOCAL@@ }
  /* Check the descriptor consumed by AllocateCb, not just a policy bit. */
  assert(description.Version == (systemDirect ? 1u : 2u));
  assert(description.Allocation.Type == (systemDirect ? 2u : 0x100u));
  assert(description.Allocation.CpuVisible == (unsigned)systemDirect);
  return systemDirect;
}
int main(void) {
  struct Class c = {256ull << 20};
  const uint64_t sizes[] = {4096,16ull<<20,(16ull<<20)+65536,25ull<<20,64ull<<20,256ull<<20};
  const char *disabled[] = {0, "", "0", "2", "true", "01", "10", "1extra"};
  for(unsigned e=0;e<sizeof(disabled)/sizeof(disabled[0]);++e) {
    environment=disabled[e];
    for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);++i) {
      assert(!direct(sizes[i],0,&c)); assert(!direct(sizes[i],1,&c));
    }
  }
  environment="1";
  for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);++i) {
    assert(direct(sizes[i],0,&c)); assert(!direct(sizes[i],1,&c));
  }
  assert(!direct((256ull<<20)+1,0,&c));
  c.MaximumBytes=16ull<<20;
  assert(direct(16ull<<20,0,&c)); assert(!direct((16ull<<20)+1,0,&c));
}
'''.replace('@@DECISION@@',decision).replace('@@HELPER@@',helper).replace('@@LOCAL@@',local)
        with tempfile.TemporaryDirectory(prefix='t6b-direct-policy-') as tmp:
            src,exe=Path(tmp)/'test.c',Path(tmp)/'test'
            src.write_text(harness)
            subprocess.run(['clang','-std=c11',str(src),'-o',str(exe)],check=True)
            run=subprocess.run([str(exe)],capture_output=True,text=True)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
