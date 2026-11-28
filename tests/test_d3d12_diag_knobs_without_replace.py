"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP3041 (TRK49R, package 3017): the traversal timing off arms set APPLE_AGX_D3D12_SPLIT_AFTER, LAUNCH_DUMP,
TRAV_OBSERVE and GATE_PROFILE but not SHADER_REPLACE (off = no transplant). shader_replace_load returned before
reading any of those knobs when SHADER_REPLACE was unset, so the off arms had no launch records, no observer, no
split after the kernel and no setup receipt, and the on/off comparison ran two different job structures. Every
diagnostic knob of the loader must be read whatever SHADER_REPLACE says; the setup receipt is always written.
The same early return made the M2 fold gate (APPLE_AGX_D3D12_FOLD_GATE, no blob by design, KIT-FOLDABR) inert.
Executes the real shader_replace_load body on the host with a stubbed environment.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_umd_staging_write_watch import function

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers/apple-agx/mesa/winsys"
SOURCE = WINSYS / "agx_d3d12_windows.cpp"

HARNESS = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
typedef int BOOL; typedef unsigned DWORD; typedef unsigned UINT; typedef long HRESULT; typedef long long LONGLONG;
typedef void *PVOID; typedef void *PINIT_ONCE; typedef void *HANDLE;
union LARGE_INTEGER { LONGLONG QuadPart; };
#define TRUE 1
#define CALLBACK
#define MAX_PATH 260
#define S_OK 0L
#define E_INVALIDARG ((HRESULT)0x80070057L)
#define GENERIC_READ 0
#define FILE_SHARE_READ 0
#define OPEN_EXISTING 0
#define FILE_ATTRIBUTE_NORMAL 0
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define _TRUNCATE ((size_t)-1)
static void strncpy_s(char *d, size_t n, const char *s, size_t) { strncpy(d, s, n - 1); d[n - 1] = 0; }
static std::map<std::string, std::string> env;
static DWORD GetEnvironmentVariableA(const char *name, char *out, DWORD cap) {
  auto it = env.find(name);
  if (it == env.end()) return 0;
  if (it->second.size() >= cap) return DWORD(it->second.size() + 1);
  memcpy(out, it->second.c_str(), it->second.size() + 1);
  return DWORD(it->second.size());
}
static HANDLE CreateFileA(const char *, int, int, void *, int, int, void *) { return INVALID_HANDLE_VALUE; }
static BOOL GetFileSizeEx(HANDLE, LARGE_INTEGER *) { return 0; }
static BOOL ReadFile(HANDLE, void *, DWORD, DWORD *, void *) { return 0; }
static BOOL CloseHandle(HANDLE) { return TRUE; }
static unsigned setups; static UINT setup_flags;
static void AdmissionUmdDiagnostic(const char *name, HRESULT, const UINT *v, UINT) {
  if (!strcmp(name, "measure-d3d12-shader-replace-setup")) { ++setups; setup_flags = v[0]; }
}
@@SPEC@@
@@GLOBALS@@
@@LOAD@@
int main() {
  /* the EXP3041 off-arm environment: no SHADER_REPLACE */
  env["APPLE_AGX_D3D12_SPLIT_TAGS"] = "7aa43c6c";
  env["APPLE_AGX_D3D12_SPLIT_AFTER"] = "7aa43c6c";
  env["APPLE_AGX_D3D12_LAUNCH_DUMP"] = "7aa43c6c";
  env["APPLE_AGX_D3D12_TRAV_OBSERVE"] = "1";
  env["APPLE_AGX_D3D12_GATE_PROFILE"] = "trav";
  shader_replace_load(nullptr, nullptr, nullptr);
  if (g_launch_dump_tag != 0x7aa43c6cu || g_split_after_tag != 0x7aa43c6cu || !g_trav_observe ||
      g_shader_replace_profile != AGX_GATE_PROFILE_TRAV || setups != 1u) {
    fprintf(stderr, "OFF_ARM_KNOBS dump=%x after=%x observe=%u profile=%u setups=%u\n", g_launch_dump_tag,
            g_split_after_tag, g_trav_observe, g_shader_replace_profile, setups);
    return 1;
  }
  assert(!g_shader_replace_data && setup_flags == (8u | 16u | 32u | (AGX_GATE_PROFILE_TRAV << 2)));
  /* KIT-FOLDABR's gate arm: FOLD_GATE without SHADER_REPLACE (the fold gate has no blob by design) */
  env.clear(); setups = 0; g_launch_dump_tag = 0; g_shader_replace_gate = 0; g_shader_replace_profile = 0;
  env["APPLE_AGX_D3D12_FOLD_GATE"] = "97ae4b027aa43c6c:3:C:\\k48";
  env["APPLE_AGX_D3D12_GATE_PROFILE"] = "trav";
  env["APPLE_AGX_D3D12_LAUNCH_DUMP"] = "7aa43c6c";
  shader_replace_load(nullptr, nullptr, nullptr);
  if (!g_fold_gate || g_shader_replace_gate != 3u || g_shader_replace_hash != 0x97ae4b027aa43c6cull ||
      strcmp(g_shader_replace_dir, "C:\\k48") || setups != 1u || !(setup_flags & 64u)) {
    fprintf(stderr, "FOLD_GATE_KNOBS fold=%u nth=%u setups=%u\n", g_fold_gate, g_shader_replace_gate, setups);
    return 1;
  }
  puts("DIAG_KNOBS_OK");
  return 0;
}
'''


def globals_block(text):
    start = text.index("static INIT_ONCE g_shader_replace_once")
    end = text.index("static BOOL CALLBACK shader_replace_load")
    return "\n".join(l for l in text[start:end].splitlines() if not l.startswith("static INIT_ONCE"))


class DiagnosticKnobsWithoutReplace(unittest.TestCase):
    def test_off_arm_environment_reads_every_knob(self):
        text = SOURCE.read_text()
        load = function(text, "shader_replace_load")
        self.assertTrue(load, "shader_replace_load not found")
        spec = (WINSYS / "agx_win32_shader_replace.h").read_text()
        code = HARNESS.replace("@@SPEC@@", spec).replace("@@GLOBALS@@", globals_block(text)).replace("@@LOAD@@", load)
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / "t.cpp", Path(d) / "t"
            src.write_text(code)
            build = subprocess.run(["c++", "-std=c++17", "-w", "-o", str(exe), str(src)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr[-3000:])
            run = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr + run.stdout)
        self.assertIn("DIAG_KNOBS_OK", run.stdout)


if __name__ == "__main__":
    unittest.main()
