"""DxgkDdiCreateDevice admits every device dxgkrnl asks for.

OBS-GAMES 2026-12-24: 66 creations refused with STATUS_INVALID_PARAMETER by a
fixed quota of 64 live devices; Portal 2 and Counter-Strike did not start.
"""

import os
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers/apple-agx/render-admission"

# Just enough of the WDK for the real DxgkDdiCreateDevice body.
PRELUDE = r"""
#include "render_objects.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int NTSTATUS; typedef void *HANDLE; typedef void VOID;
typedef unsigned int ULONG; typedef unsigned char KIRQL;
typedef void *PDEVICE_OBJECT;
#define _Use_decl_annotations_
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xc000000d)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xc00000bb)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xc000009a)
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xc0000008)
#define NT_SUCCESS(s) ((s) >= 0)
#define POOL_FLAG_NON_PAGED 0
#define ADMISSION_POOL_TAG 0
#define ExAllocatePool2(f, n, t) (PoolEmpty ? NULL : malloc(n))
#define ExFreePoolWithTag(p, t) free(p)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define KeGetCurrentIrql() ((KIRQL)0)
typedef struct { struct { ULONG Value; } Flags; HANDLE hDevice; HANDLE hKmdProcess;
                 ULONG Pasid; } DXGKARG_CREATEDEVICE;
typedef struct { ADMISSION_OBJECT_ADAPTER ObjectAdapter; int Started;
                 PDEVICE_OBJECT PhysicalDeviceObject; } ADMISSION_CONTEXT;
typedef struct { ADMISSION_OBJECT_DEVICE Object; } ADMISSION_DEVICE;
static int PoolEmpty; static NTSTATUS AttachStatus;
static ULONG GateReason; static NTSTATUS GateStatus;
static void AdmissionRecordGpuvaG3DeviceInput(PDEVICE_OBJECT o,
    const DXGKARG_CREATEDEVICE *a, KIRQL i) { (void)o; (void)a; (void)i; }
static void AdmissionRecordDeviceGate(ADMISSION_CONTEXT *c,
    const DXGKARG_CREATEDEVICE *a, ULONG r, NTSTATUS s) {
  (void)c; (void)a; GateReason = r; GateStatus = s; }
static NTSTATUS AdmissionGpuvaG3AttachDevice(ADMISSION_CONTEXT *c,
    ADMISSION_DEVICE *d, HANDLE h) { (void)c; (void)d; (void)h; return AttachStatus; }
static void AdmissionMemoryPoolRestartConfirm(ADMISSION_CONTEXT *c) { (void)c; }
"""

MAIN = r"""
static NTSTATUS create(ADMISSION_CONTEXT *a, ULONG flags, HANDLE runtime) {
  DXGKARG_CREATEDEVICE args = {{flags}, runtime, (HANDLE)2, 0};
  return AdmissionDdiCreateDevice(a, &args);
}
#define EXPECT(call, status, reason) do { NTSTATUS s_ = (call); \
  if (s_ != (status) || GateReason != (reason) || GateStatus != s_) { \
    printf("line %d status %08x reason %u\n", __LINE__, (unsigned)s_, GateReason); \
    return 1; } } while (0)
int main(void) {
  ADMISSION_CONTEXT a; unsigned i;
  memset(&a, 0, sizeof(a));
  AdmissionObjectsInitializeAdapter(&a.ObjectAdapter);
  EXPECT(create(&a, 0, (HANDLE)1), STATUS_INVALID_PARAMETER, 2);
  AdmissionObjectsStartAdapter(&a.ObjectAdapter); a.Started = 1;
  /* The desktop of 2026-12-24 and then a new process. */
  for (i = 0; i < 200; ++i) EXPECT(create(&a, 0, (HANDLE)1), STATUS_SUCCESS, 0);
  EXPECT(create(&a, 0x80, (HANDLE)1), STATUS_NOT_SUPPORTED, 3);
  EXPECT(create(&a, 0, NULL), STATUS_INVALID_PARAMETER, 4);
  PoolEmpty = 1;
  EXPECT(create(&a, 0, (HANDLE)1), STATUS_INSUFFICIENT_RESOURCES, 5);
  PoolEmpty = 0; AttachStatus = STATUS_INVALID_HANDLE;
  EXPECT(create(&a, 0, (HANDLE)1), STATUS_INVALID_HANDLE, 7);
  AttachStatus = 0;
  if (a.ObjectAdapter.DeviceCount != 200) return 2;
  a.ObjectAdapter.DeviceCount = 0xffffffffu;
  /* Exhaustion is never reported as a bad argument. */
  EXPECT(create(&a, 0, (HANDLE)1), STATUS_INSUFFICIENT_RESOURCES, 6);
  return 0;
}
"""


def build(directory, name, sources, *flags):
    binary = Path(directory) / name
    subprocess.run([
        os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
        "-Werror", "-g", *flags, "-I", str(RENDER / "include"),
        *(str(source) for source in sources), "-o", str(binary),
    ], check=True, cwd=ROOT)
    return binary


class RenderDeviceCountTests(unittest.TestCase):
    SOURCES = (RENDER / "tests/render_device_count_test.c", RENDER / "src/objects.c")

    def test_new_process_after_a_full_desktop(self):
        with tempfile.TemporaryDirectory() as temp:
            subprocess.run([str(build(temp, "count", self.SOURCES,
                                      "-fsanitize=address,undefined"))], check=True)

    def test_level_zero_threads_share_the_count(self):
        with tempfile.TemporaryDirectory() as temp:
            subprocess.run([str(build(temp, "race", self.SOURCES,
                                      "-fsanitize=thread")), "threads"], check=True)

    def test_create_device_ddi_names_every_refusal(self):
        text = (RENDER / "src/callbacks.c").read_text()
        start = text.index("_Use_decl_annotations_ NTSTATUS AdmissionDdiCreateDevice(")
        body = text[start:text.index(
            "_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyDevice(", start)]
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "ddi.c"
            source.write_text(PRELUDE + body + MAIN)
            binary = build(temp, "ddi", (source, RENDER / "src/objects.c"),
                           "-DAPPLE_AGX_GPUVA_G3_QUALIFICATION",
                           "-Wno-unused-parameter", "-Wno-unused-function")
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout)


if __name__ == "__main__":
    unittest.main()
