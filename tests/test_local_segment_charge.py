"""D1 (EXP3282): what one process may hold in the scan-out reserve.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a creation refused that works today: a process (DWM, a browser) may create
  more surfaces than segment 2 holds, because idle ones are trimmed;
- scan-out primaries that can never be resident together created with success,
  the device marked in error seconds later (EXP3282);
- a charge that is not released, or released twice, so that a healthy process
  is refused after some create/destroy cycles;
- one process refused for another one's memory;
- an allocation that does not depend on segment 2 counted or refused.
The arithmetic and the actual KMD creation body are executed on the host.
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_g4_segment_placement_replay import SHIM, allocation_body
from test_present_staging_surface import check_start_switch

ROOT = Path(__file__).resolve().parents[1]
KMD = ROOT / 'drivers/apple-agx/render-admission'

MAIN = r'''
int main(void) {
  ADMISSION_CONTEXT context = {1, NULL, 0, 0};
  INPUT target = {0, 0, 0xfa0000};
  ADMISSION_PRESENT_RESOURCE_DATA resource = {0};
  DXGK_ALLOCATIONINFO info = {0};
  DXGKARG_CREATEALLOCATION args = {0};
  args.NumAllocations = 1; args.pAllocationInfo = &info;
  args.pPrivateDriverData = &resource; args.PrivateDriverDataSize = sizeof(resource);
  replay_resource_valid = 1; replay_pool_present = 1;
#define MAKE() (memset(&info, 0, sizeof(info)), info.pPrivateDriverData = &target, \
  info.PrivateDriverDataSize = sizeof(target), AdmissionCreateAllocationImpl(&context, &args))
  /* A back buffer that fits is counted once, with its aligned size. */
  assert(MAKE() == STATUS_SUCCESS && replay_charge_calls == 1 && replay_charged == 0xfa0000u);
  assert(((ADMISSION_ALLOCATION_HANDLE *)info.hAllocation)->LocalChargeSlot == 7u);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  /* One that does not is an ordinary out-of-memory and leaves no handle. */
  replay_charge_refuse = 1;
  assert(MAKE() == STATUS_NO_MEMORY && info.hAllocation == NULL);
  /* What lives in segment 3 is not asked. */
  resource.Flags = ADMISSION_PRESENT_RESOURCE_POOL;
  replay_charge_calls = 0;
  assert(MAKE() == STATUS_SUCCESS && replay_charge_calls == 0);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  /* Nor are dxgkrnl's own surfaces (no resource data), which no application
   * can answer for, nor a Mesa class BO. */
  resource.Flags = 0; args.pPrivateDriverData = NULL; args.PrivateDriverDataSize = 0;
  assert(MAKE() == STATUS_SUCCESS && replay_charge_calls == 0);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  replay_pool_present = 0; target.ClassId = 1;
  assert(MAKE() == STATUS_SUCCESS && replay_charge_calls == 0);
  ExFreePoolWithTag(info.hAllocation, ADMISSION_POOL_TAG);
  return 0;
}
'''


def run_c(case, text, *sources, include=()):
    with tempfile.TemporaryDirectory(prefix='local-charge-') as tmp:
        exe = Path(tmp) / 'case'
        files = list(sources)
        if text is not None:
            src = Path(tmp) / 'case.c'
            src.write_text(text)
            files.append(src)
        built = subprocess.run(
            [os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
             '-fsanitize=address,undefined', *(f'-I{i}' for i in include),
             *map(str, files), '-o', str(exe)], capture_output=True, text=True)
        case.assertEqual(built.returncode, 0, built.stderr)
        ran = subprocess.run([str(exe)], capture_output=True, text=True)
        case.assertEqual(ran.returncode, 0, ran.stderr)


class LocalSegmentCharge(unittest.TestCase):
    def test_arithmetic(self):
        run_c(self, None, KMD / 'tests/render_local_charge_test.c', include=[KMD / 'include'])

    def test_creation_asks_only_for_segment_2_presentation_surfaces(self):
        run_c(self, SHIM + allocation_body() + MAIN)

    def test_off_switch_is_exact_one_and_only_records(self):
        check_start_switch(self, 'LocalChargeOff', 'Wom1LocalChargeOff')
        source = (KMD / 'src/allocation_windows.c').read_text()
        begin = re.search(r'^static BOOLEAN AdmissionLocalChargeBegin\(.*?^}', source, re.S | re.M).group()
        self.assertIn('Context->LocalChargeOff ? 0ULL :', begin)
        self.assertIn('Allocation->WrittenPrimary != 0u, limit);', begin)

    def test_every_counted_byte_is_released_with_the_allocation(self):
        source = (KMD / 'src/allocation_windows.c').read_text()
        destroy = re.search(r'^static NTSTATUS AdmissionDestroyAllocationImpl\(.*?^}', source, re.S | re.M).group()
        self.assertLess(destroy.index('AdmissionLocalChargeEnd(context, allocation);'),
                        destroy.index('ExFreePoolWithTag('))
        end = re.search(r'^static VOID AdmissionLocalChargeEnd\(.*?^}', source, re.S | re.M).group()
        self.assertIn('Allocation->LocalChargeSlot, Allocation->LocalChargeBytes,\n      Allocation->WrittenPrimary != 0u);', end)


if __name__ == '__main__':
    unittest.main()
