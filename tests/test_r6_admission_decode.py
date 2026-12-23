"""OV6C verdict decoder (tools/agx_r6_admission_decode.py), receipt v1, v2 and v3.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The bench's next step is chosen by this decoder: 0 % admitted with reason 9 must read UNROLL,
> 50 % admitted must read WAIVER, reason 13 (FOLDED) must split on the exact argument-range
test (no overlap -> unroll valid, overlap -> real args dependency), a v1 log (EXP2974,
"other" unsplit) must not be read as a v2 verdict, the last cumulative block must win, a
log without rows gives no verdict, and values are printed in decimal (the bench once read
hex words as decimal).
"""
import io
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import agx_r6_admission_decode as d  # noqa: E402


def words(vals):
    return f'{d.TAG} hr=0x00000000 pid=1 tid=2 session=1 qpc=12345678901 ' + ' '.join(f'{v:08x}' for v in vals) + '\n'


def v1_block(ex, r6_real, r6_nopre):
    return [words([p, ex, ex * 4] + (r6_real if p == 2 else [0] * 6) + (r6_nopre if p == 2 else [0] * 6))
            for p in range(8)]


def v2_block(ex, real, seal=None, args=None, nopre=None):
    out = []
    for p in range(8):
        r = real if p == 2 else [0] * 10
        n = (nopre or real) if p == 2 else [0] * 10
        s = (seal or [0] * 8) if p == 2 else [0] * 8
        a = (args or [0] * 4) if p == 2 else [0] * 4
        out.append(words([2, p, ex, ex * 4] + r + n + s + a))
    return out


def folded(n):
    real = [0] * 10
    real[8] = n
    return real


class Decode(unittest.TestCase):
    def verdict(self, lines):
        buf = io.StringIO()
        name = d.report(d.last_block(lines), 2, out=buf)
        return name, buf.getvalue()

    def test_v1_unroll_waiver_other(self):
        self.assertEqual(self.verdict(v1_block(64, [0, 60, 4, 0, 0, 0], [0, 0, 64, 0, 0, 0]))[0],
                         'UNROLL_R6_STREAM_BEFORE_C5')
        self.assertEqual(self.verdict(v1_block(64, [40, 20, 4, 0, 0, 0], [60, 0, 4, 0, 0, 0]))[0],
                         'WAIVER_AB_BEHIND_EXP2293_GATE')
        self.assertEqual(self.verdict(v1_block(64, [3, 0, 0, 0, 0, 4664], [3, 0, 0, 0, 0, 4664]))[0],
                         'NEITHER_V1_OTHER')

    def test_v2_folded_branches(self):
        name, text = self.verdict(v2_block(4672, folded(4664), seal=[0, 0, 0, 0, 4664, 0, 0, 0],
                                           args=[0, 0, 0, 4664]))
        self.assertEqual(name, 'FOLDED_NO_ARGS_DEPENDENCY_UNROLL_VALID')
        self.assertIn('folded_seal[target=4664]', text)
        self.assertIn('executions=4672', text)  # decimal, not 0x1240
        self.assertEqual(self.verdict(v2_block(64, folded(64), seal=[0, 64] + [0] * 6, args=[0, 60, 0, 4]))[0],
                         'FOLDED_REAL_ARGS_NO_UNROLL')
        self.assertEqual(self.verdict(v2_block(64, folded(64), seal=[0, 64] + [0] * 6, args=[40, 10, 14, 0]))[0],
                         'FOLDED_UNDECIDED')

    def test_v2_other_reasons_named(self):
        real = [0] * 10
        real[5] = 64  # reason 1
        name, text = self.verdict(v2_block(64, real))
        self.assertEqual(name, 'NEITHER')
        self.assertIn('r1_unknown=64', text)

    def test_last_block_wins_and_no_receipt(self):
        lines = v1_block(64, [64, 0, 0, 0, 0, 0], [64] + [0] * 5) + v1_block(128, [64, 64, 0, 0, 0, 0], [0] * 6)
        name, text = self.verdict(lines)
        self.assertIn('executions=128', text)
        self.assertEqual(name, 'NEITHER')  # 50 % is not > 50 %
        self.assertEqual(self.verdict(['measure-soft-faults hr=0 qpc=1 00000001\n'])[0], 'NO_RECEIPT')


class DecodeV3(unittest.TestCase):
    """v3 rows of at most 32 words: the seal and the proof rows join the admission row before them"""
    @staticmethod
    def row(tag, vals):
        assert len(vals) <= 32
        return words(vals).replace(d.TAG, tag, 1)

    def block(self, ex, real, seal=None, proof=None, pair=None):
        out = []
        for p in range(8):
            r = real if p == 2 else [0] * 10
            out.append(self.row(d.TAG, [3, p, ex, ex * 4] + r + r))
            if p == 2 and seal:
                out.append(self.row(d.SEAL_TAG, [3, p] + seal))
            if proof:
                out.append(self.row(d.PROOF_TAG, [1, p, ex, ex * 4] + (proof if p in (2, 7) else [0] * 16) +
                                    (pair or [0] * 8)))
        return out

    def verdict(self, lines):
        buf = io.StringIO()
        return d.report(d.last_block(lines), 2, out=buf), buf.getvalue()

    def test_seal_row(self):
        name, text = self.verdict(self.block(64, folded(64), seal=[0, 0, 0, 0, 64, 0, 0, 0, 0, 0, 0, 64]))
        self.assertEqual(name, 'FOLDED_NO_ARGS_DEPENDENCY_UNROLL_VALID')
        self.assertIn('folded_seal[target=64]', text)
        # without its seal row a folded block decides nothing
        self.assertEqual(self.verdict(self.block(64, folded(64)))[0], 'FOLDED_UNDECIDED')

    def test_before_and_after(self):
        real = [0] * 10
        real[7] = 64
        proof = [60] + [0] * 9 + [4] + [0] * 5
        lines = self.block(64, real, proof=proof, pair=[0xab, 2, 64, 1, 0xab, 1, 512, 1])
        name, text = self.verdict(lines)
        self.assertIn('pos2 real[r12_global_uav=64]', text)
        self.assertIn('pos2 proof[free=60 r10_conflict=4] last_conflict vertex heap=000000ab at256=2 bytes=64', text)
        self.assertEqual(d.last_block(lines)[7]['proof'], proof)  # rows after the last admission row
        # a proof row of another position is not taken
        lines = [self.row(d.TAG, [3, 0, 1, 1] + real + real), self.row(d.PROOF_TAG, [1, 5, 1, 1] + proof + [0] * 8)]
        self.assertNotIn('proof', list(d.rows(lines))[0])


class SealWiring(unittest.TestCase):
    """the PF1 seal-cause bits reach the receipt and decide nothing"""
    ROOT = Path(__file__).resolve().parents[1] / 'drivers/apple-agx/mesa/winsys'

    def test_bits_and_flow(self):
        h = (self.ROOT / 'agx_win32_expand_ahead.h').read_text()
        for line in ('#define AGX_WIN32_FOLD_SEAL_ARGS 0x10u', '#define AGX_WIN32_FOLD_SEAL_COUNT 0x20u',
                     '#define AGX_WIN32_FOLD_SEAL_TARGET 0x40u', '#define AGX_WIN32_FOLD_SEAL_KIND_SHIFT 6u',
                     '#define AGX_WIN32_FOLD_MARK_RENDER 1u', '#define AGX_WIN32_FOLD_MARK_COMPUTE 2u'):
            self.assertIn(line, h)
        # agx_win32_fold_kind is unchanged: any mark -> the kind flag only
        self.assertIn('return batch->windows_fold_marks & ~AGX_WIN32_FOLD_MARK_SEAL ? AGX_WIN32_FOLD_KIND_FLAG : 0u;', h)  # B-E: MARK_SEAL is not a fold mark
        emit = (self.ROOT / 'agx_win32_indirect_stream_emit.h').read_text()
        at = emit.index('/* FOLD-SEAL receipt')
        self.assertLess(at, emit.index('   if (agx_win32_fold_owner(wb) == render)\n      return;', at))
        self.assertGreater(at, emit.index('   if (reason) {\n      agx_win32_fold_refused(ctx, reason);'))
        batch = (self.ROOT / 'agx_win32_gpuva_batch.c').read_text()
        self.assertIn('agx_win32_fold_kind(batch) |\n                                agx_win32_fold_seal_kind(batch));', batch)
        self.assertIn('AgxWin32BatchKindHook(2u | agx_win32_fold_kind(batch) | agx_win32_expansion_kind(batch) |', batch)  # compute kind unchanged
        cpp = (self.ROOT / 'agx_d3d12_windows.cpp').read_text()
        self.assertIn('const unsigned seal = (kind >> 10) & 7u;', cpp)
        # 0x400 >> 8 = 4: neither the prelude bit (1) nor AGX_D3D12_JOB_FOLDED (2)
        self.assertEqual((0x400 >> 8) & 3, 0)


if __name__ == '__main__':
    unittest.main()
