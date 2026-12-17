"""D2 (EXP3193): native ring release before non-native DestroyProcess refusals.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3193: after Portal 2's device removal the pool receipt kept
NativeStagingBytes 62914560 (all four global native ring slots), and every
later process in the boot got measure-native-ring-map 0x8876017c for all four
arenas. A ring was freed only at the very end of AdmissionDdiDestroyProcess,
so any earlier refusal (scene, refs, uncertain graph, storage, shadow) kept
the rings for the rest of the boot.

1. Contract on the real AdmissionDdiDestroyProcess: the idle-ring claim runs
   before the first non-native refusal, and every refusal records its result
   for Wom1NativeRingState (no bare STATUS_DEVICE_BUSY return). RED on the
   3079 source 56e48caa3.
2. The real AdmissionG3NativeClaimKeepReason proof: rings are released only
   when no logical, resident or pending shadow PTE names a ring page and the
   TLB state is settled (no uncertain graph, no job in flight, no queued or
   quarantined private scene).
The ring-manager side (claim, release, keep, receipts for (i)/(ii)/(iii)) is
executed by tests/native_staging_windows_test.c (test_g4_native_staging_lifetime).
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"
SHARED = ROOT / "drivers/apple-agx/shared"
G3 = "drivers/apple-agx/render-admission/src/gpuva_g3_windows.c"
BASE_3079 = "56e48caa3"


def destroy_body(source):
    start = source.index("_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyProcess(")
    end = source.index("NTSTATUS AdmissionGpuvaG3AttachDevice(", start)
    return source[start:end]


def contract_errors(source):
    body = destroy_body(source)
    errors = []
    claim = body.find("AdmissionNativeStagingClaimIdle(")
    scene = body.find("s->Queued || s->Quarantined")
    if claim < 0:
        errors.append("no idle-ring claim in DestroyProcess")
    elif scene < 0 or claim > scene:
        errors.append("idle-ring claim is not before the scene refusal")
    if "AdmissionNativeStagingClaimFinish(" not in body:
        errors.append("claim is never finished")
    if re.search(r"return\s+STATUS_DEVICE_BUSY\s*;", body):
        errors.append("a DEVICE_BUSY refusal is not recorded")
    for code in ("NATIVE_BUSY", "SCENE", "STORAGE", "SHADOW", "BOOTSTRAP", "OK"):
        if "ADMISSION_NATIVE_DESTROY_" + code not in body:
            errors.append("result %s is not recorded" % code)
    return errors


HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned int UINT, ULONG;
typedef unsigned long long ULONGLONG;
typedef unsigned char BOOLEAN;
#define TRUE 1
#define FALSE 0
#include "apple_agx_gpuva_g3_translation.h"
#include "render_native_staging_receipt.h"
typedef struct { ULONGLONG Low, High; } ADMISSION_NATIVE_CLAIM;
static BOOLEAN AdmissionNativeStagingClaimHolds(const ADMISSION_NATIVE_CLAIM *c, ULONGLONG ipa) {
  return ipa != 0 && ipa >= c->Low && ipa < c->High;
}
typedef struct _ADMISSION_G3_TABLE_SHADOW {
  struct _ADMISSION_G3_TABLE_SHADOW *Next;
  APPLE_AGX_GPUVA_G3_LOGICAL_PTE *LogicalPtes, *ResidentPtes, *PendingPtes;
} ADMISSION_G3_TABLE_SHADOW;
typedef struct _ADMISSION_G3_PRIVATE_SCENE {
  struct _ADMISSION_G3_PRIVATE_SCENE *Next; ULONG Queued, Quarantined;
} ADMISSION_G3_PRIVATE_SCENE;
typedef struct {
  struct { unsigned int Uncertain, JobInFlight; } Graph;
  ADMISSION_G3_PRIVATE_SCENE *PrivateScenes;
  ADMISSION_G3_TABLE_SHADOW *TableShadows;
} ADMISSION_G3_PROCESS;
#define APPLE_AGX_NATIVE_STAGING 1
@HELPER@
static APPLE_AGX_GPUVA_G3_LOGICAL_PTE L[8192], R[8192], P[8192];
int main(void) {
  ADMISSION_NATIVE_CLAIM ring = {0x40000000ULL, 0x40020000ULL};
  ADMISSION_G3_TABLE_SHADOW second = {NULL, NULL, NULL, NULL};
  ADMISSION_G3_TABLE_SHADOW first = {&second, L, R, P};
  ADMISSION_G3_PRIVATE_SCENE scene = {NULL, 0, 0};
  ADMISSION_G3_PROCESS p;
  memset(&p, 0, sizeof(p)); p.TableShadows = &first; p.PrivateScenes = &scene;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == 0u);
  /* A foreign valid page and a stale (invalid, non-native) ring page. */
  R[3].Flags = APPLE_AGX_GPUVA_G3_VALID; R[3].GuestIpa = 0x50000000ULL;
  L[9].GuestIpa = 0x40010000ULL;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == 0u);
  /* Settled TLB state is required. */
  p.Graph.Uncertain = 1u;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_UNCERTAIN);
  p.Graph.Uncertain = 0u; p.Graph.JobInFlight = 1u;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_UNCERTAIN);
  p.Graph.JobInFlight = 0u; scene.Queued = 1u;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_UNCERTAIN);
  scene.Queued = 0u; scene.Quarantined = 1u;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_UNCERTAIN);
  scene.Quarantined = 0u;
  /* Any shadow kind naming a ring page keeps the rings. */
  L[9].Flags = APPLE_AGX_GPUVA_G3_VALID;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_PTE);
  L[9].Flags = 0u;
  R[8191].Flags = APPLE_AGX_GPUVA_G3_VALID; R[8191].GuestIpa = 0x4001f000ULL;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_PTE);
  R[8191].Flags = 0u;
  P[0].NativeIpa = 0x40004000ULL; /* acknowledged native leaf, flags clear */
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_PTE);
  P[0].NativeIpa = 0ULL;
  second.ResidentPtes = R; R[5].Flags = APPLE_AGX_GPUVA_G3_VALID; R[5].NativeIpa = 0x40000000ULL;
  assert(AdmissionG3NativeClaimKeepReason(&p, &ring) == ADMISSION_NATIVE_KEEP_PTE);
  puts("D2 claim proof PASS");
  return 0;
}
"""


def helper_text(source):
    start = source.index("static ULONG AdmissionG3NativeClaimKeepReason(")
    end = source.index("\n}\n", start) + 3
    return source[start:end]


LAYOUT = r"""
#include <stdio.h>
#include <string.h>
#include "render_native_staging_receipt.h"
int main(int argc, char **argv) {
  ADMISSION_NATIVE_RING_STATE s;
  FILE *f;
  memset(&s, 0, sizeof(s));
  s.Version = ADMISSION_NATIVE_RING_STATE_VERSION; s.Bytes = sizeof(s);
  s.Sequence = 7; s.LastEvent = ADMISSION_NATIVE_RING_EVENT_DESTROY;
  s.LastOsProcessId = 10052; s.LastResult = ADMISSION_NATIVE_DESTROY_SCENE;
  s.Maps = 4; s.MapRefusedFull = 24; s.DestroyCalls = 3; s.AllocationBusyScanout = 2;
  s.DestroyResults[ADMISSION_NATIVE_DESTROY_SCENE] = 1;
  s.KeepReasons[ADMISSION_NATIVE_KEEP_PTE] = 5;
  /* (i) never destroyed, (ii) refused, (iii) bound */
  s.Slots[0].OsProcessId = 10052; s.Slots[0].Bytes = 0x400000; s.Slots[0].Token = 0x16;
  s.Slots[0].Flags = ADMISSION_NATIVE_RING_CLOSING | ADMISSION_NATIVE_RING_EVER_BOUND;
  s.Slots[1].OsProcessId = 10052; s.Slots[1].Bytes = 0x800000; s.Slots[1].Token = 0x17;
  s.Slots[1].DestroyCalls = 1; s.Slots[1].LastDestroyResult = ADMISSION_NATIVE_DESTROY_SCENE;
  s.Slots[3].OsProcessId = 10052; s.Slots[3].Bytes = 0x2000000; s.Slots[3].Token = 0x19;
  s.Slots[3].Bindings = 2; s.Slots[3].BusyAllocations = 1; s.Slots[3].DestroyCalls = 1;
  s.Slots[3].LastDestroyResult = ADMISSION_NATIVE_DESTROY_NATIVE_BUSY;
  if (argc != 2 || !(f = fopen(argv[1], "wb"))) return 1;
  fwrite(&s, sizeof(s), 1, f); fclose(f);
  printf("%zu\n", sizeof(s));
  return 0;
}
"""


class D2NativeRingRelease(unittest.TestCase):
    def test_decoder_matches_c_layout(self):
        import sys
        sys.path.insert(0, str(ROOT / "tools"))
        import decode_native_ring_state as dec
        with tempfile.TemporaryDirectory(prefix="d2-layout-") as path:
            tmp = Path(path)
            (tmp / "layout.c").write_text(LAYOUT)
            exe = tmp / "layout"
            built = subprocess.run(["clang", "-std=c11", "-Wall", "-Werror",
                                    "-I", str(RENDER / "include"), str(tmp / "layout.c"),
                                    "-o", str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(exe), str(tmp / "s.bin")], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(int(run.stdout), dec.SIZE)
            state = dec.decode((tmp / "s.bin").read_bytes())
        self.assertEqual((state["Sequence"], state["LastEventName"], state["LastOsProcessId"],
                          state["MapRefusedFull"], state["AllocationBusyScanout"]),
                         (7, "destroy", 10052, 24, 2))
        self.assertEqual(state["DestroyResults"], {"scene": 1})
        self.assertEqual(state["KeepReasons"], {"pte": 5})
        paths = {s["Index"]: s["D2Path"] for s in state["Slots"]}
        self.assertEqual(paths, {0: "(i) destroy-never-called", 1: "(ii) destroy-refused",
                                 3: "(iii) binding-kept"})
        self.assertEqual(state["Slots"][0]["FlagNames"], ["closing", "ever-bound"])
        self.assertEqual(hex(state["Slots"][2]["Token"]), "0x19")

    def test_destroy_process_contract(self):
        source = (ROOT / G3).read_text()
        self.assertEqual(contract_errors(source), [])

    def test_contract_red_on_3079(self):
        old = subprocess.run(["git", "-C", str(ROOT), "show", BASE_3079 + ":" + G3],
                             capture_output=True, text=True)
        if old.returncode != 0:
            self.skipTest("3079 source not available: " + old.stderr.strip())
        errors = contract_errors(old.stdout)
        self.assertIn("no idle-ring claim in DestroyProcess", errors)
        self.assertIn("a DEVICE_BUSY refusal is not recorded", errors)

    def test_claim_proof(self):
        helper = helper_text((ROOT / G3).read_text())
        with tempfile.TemporaryDirectory(prefix="d2-claim-") as path:
            tmp = Path(path)
            (tmp / "case.c").write_text(HARNESS.replace("@HELPER@", helper))
            exe = tmp / "case"
            built = subprocess.run(
                ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", "-g",
                 "-I", str(RENDER / "include"), "-I", str(SHARED / "include"),
                 str(tmp / "case.c"), "-o", str(exe)],
                capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn("D2 claim proof PASS", run.stdout)


if __name__ == "__main__":
    unittest.main()
