"""TBX-S1p-b: both StartDevice resource checks take the external display range.

WHAT REAL BUG WILL THIS TEST CATCH?
Mu publishes one more memory resource (0x300030000, 0x10000) when m1n1 has
external display pages.  AdmissionG3FirmwareResourcesPresent (lifecycle.c)
and AdmissionPlatformValidateResources (backend_platform_windows.c) refuse
every unknown memory descriptor, so with either of them unchanged the GPU
driver does not start.  The range must be taken once, at its exact size, and
must never stand in for one of the five mandatory ranges.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"
SHARED = ROOT / "drivers/apple-agx/shared"

SHIM = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "display_targets.h"
#include "j313_agx_g2.generated.h"
#include "apple_agx_local_reserve_abi.h"

typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef uint8_t UCHAR;
typedef int BOOLEAN;
typedef int32_t NTSTATUS;
#define TRUE 1
#define FALSE 0
#define _Use_decl_annotations_
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000d)
#define STATUS_DEVICE_CONFIGURATION_ERROR ((NTSTATUS)0xc0000182)
enum { CmResourceTypeInterrupt = 2, CmResourceTypeMemory = 3, CmResourceTypeDevicePrivate = 129,
       CmResourceShareDeviceExclusive = 1, CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE = 0,
       CM_RESOURCE_INTERRUPT_LATCHED = 1 };
typedef struct {
  UCHAR Type, ShareDisposition;
  uint16_t Flags;
  union {
    struct { struct { int64_t QuadPart; } Start; ULONG Length; } Memory;
    struct { ULONG Level, Vector; uint64_t Affinity; } Interrupt;
  } u;
} CM_PARTIAL_RESOURCE_DESCRIPTOR, *PCM_PARTIAL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_PARTIAL_RESOURCE_DESCRIPTOR PartialDescriptors[16]; } PARTIAL_LIST;
typedef struct { PARTIAL_LIST PartialResourceList; } CM_FULL_RESOURCE_DESCRIPTOR, *PCM_FULL_RESOURCE_DESCRIPTOR;
typedef struct { ULONG Count; CM_FULL_RESOURCE_DESCRIPTOR List[1]; } CM_RESOURCE_LIST, *PCM_RESOURCE_LIST;
typedef struct {
  struct { PCM_RESOURCE_LIST TranslatedResourceList; } DeviceInformation;
  APPLE_AGX_LOCAL_RESERVE_RECEIPT LocalReserveReceipt;
} ADMISSION_CONTEXT;

/* PRODUCTION */

static CM_RESOURCE_LIST list;
static ADMISSION_CONTEXT context;
static int failures;

static CM_PARTIAL_RESOURCE_DESCRIPTOR *Add(void) {
  PARTIAL_LIST *p = &list.List[0].PartialResourceList;
  CM_PARTIAL_RESOURCE_DESCRIPTOR *d = &p->PartialDescriptors[p->Count++];
  memset(d, 0, sizeof(*d));
  d->ShareDisposition = CmResourceShareDeviceExclusive;
  return d;
}
static void Memory(uint64_t base, ULONG bytes) {
  CM_PARTIAL_RESOURCE_DESCRIPTOR *d = Add();
  d->Type = CmResourceTypeMemory;
  d->u.Memory.Start.QuadPart = (int64_t)base;
  d->u.Memory.Length = bytes;
}
static void Standing(int gpu) {
  CM_PARTIAL_RESOURCE_DESCRIPTOR *d;
  memset(&list, 0, sizeof(list));
  list.Count = 1u;
  Memory(J313_AGX_G2_SGX_MMIO_BASE, J313_AGX_G2_SGX_MMIO_SIZE);
  if (gpu)
    Memory(J313_AGX_G2_GPU_BASE, J313_AGX_G2_GPU_SIZE);
  Memory(J313_AGX_G2_HANDOFF_BASE, J313_AGX_G2_HANDOFF_SIZE);
  Memory(J313_AGX_G2_POWER_BROKER_BASE, J313_AGX_G2_POWER_BROKER_SIZE);
  Memory(context.LocalReserveReceipt.GuestIpa, (ULONG)context.LocalReserveReceipt.Bytes);
  d = Add();
  d->Type = CmResourceTypeInterrupt;
  d->Flags = CM_RESOURCE_INTERRUPT_LATCHED;
  d->u.Interrupt.Vector = 2304u;
}
static void Expect(int ok, const char *what) {
  int preflight = AdmissionG3FirmwareResourcesPresent(&context) != FALSE;
  int validate = AdmissionPlatformValidateResources(&context) == STATUS_SUCCESS;
  if (preflight != ok || validate != ok) {
    fprintf(stderr, "%s: preflight %d, validate %d, expected %d\n", what, preflight, validate, ok);
    ++failures;
  }
}

int main(void) {
  context.DeviceInformation.TranslatedResourceList = &list;
  context.LocalReserveReceipt.Magic = APPLE_AGX_LOCAL_RESERVE_MAGIC;
  context.LocalReserveReceipt.Version = APPLE_AGX_LOCAL_RESERVE_VERSION;
  context.LocalReserveReceipt.Valid = 1u;
  context.LocalReserveReceipt.GuestIpa = UINT64_C(0x8e0000000);
  context.LocalReserveReceipt.HostPa = UINT64_C(0x8e0000000);
  context.LocalReserveReceipt.Bytes = APPLE_AGX_LOCAL_RESERVE_MAX_BYTES;
  Standing(1);
  Expect(1, "standing resources");
  Memory(UINT64_C(0x300030000), 0x10000u);
  Expect(1, "with the display range");
  Memory(UINT64_C(0x300030000), 0x10000u);
  Expect(0, "display range twice");
  Standing(1);
  Memory(UINT64_C(0x300030000), 0x4000u);
  Expect(0, "short display range");
  Standing(1);
  Memory(UINT64_C(0x300040000), 0x10000u);
  Expect(0, "display range elsewhere");
  Standing(0);
  Memory(UINT64_C(0x300030000), 0x10000u);
  Expect(0, "display range in place of the GPU range");
  if (failures)
    return 1;
  puts("display instance resources: OK");
  return 0;
}
"""


def body(path, name, kind):
    source = path.read_text()
    match = re.search(r"(?:static )?" + kind + r"\s+" + name + r"\s*\([^;{]*\)\s*\{", source)
    if match is None:
        raise AssertionError(f"{path.name}: no function {name}")
    depth, cursor = 1, match.end()
    while depth:
        depth += (source[cursor] == "{") - (source[cursor] == "}")
        cursor += 1
    return source[match.start():cursor]


class RenderDisplayInstanceResources(unittest.TestCase):
    def test_both_start_checks_take_the_display_range(self):
        production = "\n".join([
            body(RENDER / "src/lifecycle.c", "AdmissionG3FirmwareResourcesPresent", "BOOLEAN"),
            body(RENDER / "src/backend_platform_windows.c",
                 "AdmissionPlatformValidateResources", "NTSTATUS")])
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "resources.c"
            binary = Path(directory) / "resources"
            source.write_text(SHIM.replace("/* PRODUCTION */", production))
            built = subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-I", str(RENDER / "include"), "-I", str(SHARED / "include"),
                str(source), "-o", str(binary)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == "__main__":
    unittest.main()
