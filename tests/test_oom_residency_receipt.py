import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RA = ROOT / 'drivers/apple-agx/render-admission'
sys.path.insert(0, str(ROOT / 'tools'))
import oom_residency  # noqa: E402


def body(text, name):
    start = text.index(name)
    return text[start:text.index('\n}\n', start) + 3]


class OomResidencyReceipt(unittest.TestCase):
    def test_kmd_counts_both_directions_and_replacements(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        OOM note U3/U8 (architect 2026-11-19, receipt-only): the counters
        must count only segment 3 <-> system memory TRANSFERs (not 3 -> 3 or
        aperture moves), a re-placement only when a pool placement that had
        existed is placed again from zero bytes and the place succeeded, and
        the receipt must carry its version and size. A swapped segment test
        or a count before success would misread whether VidMm evicts at all.
        """
        paging = (RA / 'src/paging_windows.c').read_text()
        transfer = paging[paging.index('case DXGK_OPERATION_TRANSFER:'):paging.index('case DXGK_OPERATION_FILL:')]
        self.assertIn('Args->Transfer.Source.SegmentId == ADMISSION_MEMORY_POOL_SEGMENT &&\n'
                      '        Args->Transfer.Destination.SegmentId == 0u', transfer)
        self.assertIn('Args->Transfer.Source.SegmentId == 0u &&\n'
                      '               Args->Transfer.Destination.SegmentId ==\n'
                      '                   ADMISSION_MEMORY_POOL_SEGMENT', transfer)
        self.assertLess(transfer.index('OomResidency.OutOps'), transfer.index('OomResidency.InOps'))
        g3 = (RA / 'src/gpuva_g3_paging_windows.c').read_text()
        place = g3[g3.index('const BOOLEAN again'):g3.index('handle->PoolPlacedOnce = 1u;') + 40]
        self.assertIn('handle->PoolPlacement.Bytes == 0ULL &&\n                            handle->PoolPlacedOnce != 0u', place)
        self.assertLess(place.index('placed = AdmissionPoolDemandPlace('), place.index('if (placed == AdmissionPoolPlaced)'))
        self.assertLess(place.index('if (placed == AdmissionPoolPlaced)'), place.index('RePlaceOps'))
        receipts = (RA / 'src/receipts.c').read_text()
        profile = body(receipts, 'AdmissionRecordPagingProfile(\n')
        self.assertIn('Context->OomResidency.Version = 1u;', profile)
        self.assertIn('WriteBinary(key, L"Wom1OomResidency"', profile)
        header = (RA / 'include/render_admission.h').read_text()
        struct_text = header[header.index('typedef struct _ADMISSION_OOM_RESIDENCY {'):
                             header.index('} ADMISSION_OOM_RESIDENCY;')]
        self.assertIn('ULONG Version, Bytes;', struct_text)
        self.assertIn('volatile LONG64 OutOps, OutBytes, InOps, InBytes;', struct_text)
        self.assertIn('volatile LONG64 RePlaceOps, RePlaceBytes;', struct_text)

    def test_decoder(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The bench reads the raw registry dump; the decoder must refuse a
        value of another size or version instead of printing wrong numbers.
        """
        good = struct.pack('<II6q', 1, 56, 3, 3 << 20, 2, 2 << 20, 1, 1 << 20).hex()
        with tempfile.TemporaryDirectory() as tmp:
            f = Path(tmp) / 'kmd.txt'
            f.write_text('Wom1GpuReset 00\nWom1OomResidency %s\nX = 1\n' % good)
            self.assertEqual(oom_residency.line(f),
                             'OOM_RESIDENCY out_ops=3 out_mib=3.0 in_ops=2 in_mib=2.0 replace_ops=1 replace_mib=1.0')
            f.write_text('Wom1OomResidency %s\n' % struct.pack('<II6q', 2, 56, 0, 0, 0, 0, 0, 0).hex())
            self.assertEqual(oom_residency.line(f), 'OOM_RESIDENCY bad-header-2-56')
            f.write_text('Wom1OomResidency 0100\n')
            self.assertEqual(oom_residency.line(f), 'OOM_RESIDENCY bad-size-2')
            f.write_text('Wom1GpuReset 00\n')
            self.assertEqual(oom_residency.line(f), 'OOM_RESIDENCY absent')


if __name__ == '__main__':
    unittest.main()
