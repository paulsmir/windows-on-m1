"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Old kits' UMD logs may be gzip-compressed (PATH.gz): the guard must read them exactly like the plain logs.
The acceptance kits' displayed-frames guard (tools/agx_displayed_frames.py, thresholds registered by the architect on
2026-12-02) must FAIL a package whose GM frames stop reaching layer 1 (below 95.0 % of the UMD presents, absolute) or whose
GM presents per second in the PERF window (agx_gm_perf.py anchor + 10 s, 60 s) fall more than 5 % under the pinned standing
reference. It must be INVALID, never PASS, on a stale or undecodable receipt, a log without presents or a QPC rate, a short
window, or no reference. It must reproduce the standing reference from the 3022 acceptance arms (EXP3042 p1 / p2: 47.600 /
47.567 /s, REF 47.58) and fail C2 on (EXP3037 pon 29.68 /s).
"""
import io
from pathlib import Path
import struct
import tempfile
import unittest

from test_d3d12_latency_schedule import ROOT, load

T = load(ROOT / 'tools/agx_displayed_frames.py', 'agx_displayed_frames')
M = T.M
EXPS = ROOT.parents[2] / '.local/experiments'
if not EXPS.exists():
    EXPS = ROOT / '.local/experiments'


def receipt(path, set3, accepted1):
    b = bytearray(M.SIZE)
    struct.pack_into('<i', b, M.OFFSETS['Version'], M.VERSION)
    struct.pack_into('<i', b, M.OFFSETS['Bytes'], M.SIZE)
    struct.pack_into('<i', b, M.OFFSETS['Set3Calls'], set3)
    struct.pack_into('<i', b, M.OFFSETS['AcceptedIds1'], accepted1)
    Path(path).write_text(f'Wom1MpoReceipt {bytes(b).hex()}\n')


def umd(path, presents, seconds, qpc_rate=24_000_000, other=0):
    rate = qpc_rate
    lines = []
    for k in range(20):
        lines.append(f'measure-gpu-completion hr=0x00000000 pid=7 tid=1 session=1 qpc={1000 + k} 0000000{k % 9} 00000000 '
                     f'00000000 00000011 00000000 00000001 00000000 00000000 00000000 00000000 00000000 '
                     f'{rate & 0xffffffff:08x} {rate >> 32:08x}')
    step = int(seconds * rate / max(presents - 1, 1))
    lines += [f'measure-d3d12-present hr=0x00000000 pid=7 tid=1 session=1 qpc={5000 + i * step} 0 1' for i in range(presents)]
    lines += [f'measure-d3d12-present hr=0x00000000 pid=9 tid=1 session=1 qpc={9000 + i} 0 1' for i in range(other)]
    Path(path).write_text('\n'.join(lines) + '\n')


class DisplayedFrames(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='displayed-frames-')
        self.addCleanup(self.tmp.cleanup)
        self.d = Path(self.tmp.name)

    def arm(self, name, rate, share, seconds=98.0, set3=(10, 500), **kw):
        presents = int(rate * seconds) + 1
        pre, post, log = self.d / f'{name}-pre.txt', self.d / f'{name}-post.txt', self.d / f'{name}-umd.log'
        receipt(pre, set3[0], 1000)
        receipt(post, set3[1], 1000 + int(round(share * presents)))
        umd(log, presents, seconds, **kw)
        return (name, str(pre), str(post), str(log))

    def run_verdict(self, ref, *arms):
        out = io.StringIO()
        return T.verdict(ref, list(arms), out=out), out.getvalue()

    def test_pass_at_the_standing_values(self):
        v, out = self.run_verdict(T.REF_PPS_3022, self.arm('p1', 47.6, 0.971), self.arm('p2', 47.5, 0.971))
        self.assertEqual(v, 'PASS', out)

    def test_flip_share_threshold_is_95_0_percent_absolute(self):
        self.assertEqual(self.run_verdict(40.0, self.arm('a', 40.0, 0.9502))[0], 'PASS')
        v, out = self.run_verdict(40.0, self.arm('a', 40.0, 0.9490))
        self.assertEqual(v, 'FAIL', out)
        self.assertIn('(min 95.0 %) |', out)

    def test_rate_threshold_is_95_percent_of_the_reference(self):
        self.assertEqual(self.run_verdict(40.0, self.arm('a', 38.1, 0.97))[0], 'PASS')
        v, out = self.run_verdict(40.0, self.arm('a', 37.9, 0.97))
        self.assertEqual(v, 'FAIL', out)

    def test_window_starts_after_the_last_loading_gap(self):
        # presents every 2 s for 12 s (loading), then steady 40 /s: the window must exclude the loading part
        name = 'g'
        pre, post, log = self.d / 'g-pre.txt', self.d / 'g-post.txt', self.d / 'g-umd.log'
        rate = 24_000_000
        q = [i * 2 * rate for i in range(7)] + [14 * rate + i * rate // 40 for i in range(40 * 90)]
        lines = [f'measure-gpu-completion hr=0x00000000 pid=7 tid=1 session=1 qpc=1 0 0 0 11 0 1 0 0 0 0 0 '
                 f'{rate:08x} 00000000']
        lines += [f'measure-d3d12-present hr=0x00000000 pid=7 tid=1 session=1 qpc={x} 0 1' for x in q]
        log.write_text('\n'.join(lines) + '\n')
        receipt(pre, 1, 0)
        receipt(post, 2, len(q))
        v, out = self.run_verdict(40.0, (name, str(pre), str(post), str(log)))
        self.assertEqual(v, 'PASS', out)
        self.assertIn('perf_window_presents_per_s 40.00', out)

    def test_unreadable_inputs_are_invalid_not_pass(self):
        cases = {
            'stale receipt': self.arm('s', 40.0, 0.97, set3=(10, 10)),
            'no QPC rate': self.arm('r', 40.0, 0.97, qpc_rate=0),
            'short window': self.arm('n', 40.0, 0.97, seconds=12.0),
        }
        for why, a in cases.items():
            with self.subTest(why=why):
                self.assertEqual(self.run_verdict(40.0, a)[0], 'INVALID')
        bad = self.arm('x', 40.0, 0.97)
        Path(bad[2]).write_text('Wom1MpoReceipt 00\n')
        self.assertEqual(self.run_verdict(40.0, bad)[0], 'INVALID')
        self.assertEqual(self.run_verdict(0, self.arm('y', 40.0, 0.97))[0], 'INVALID')

    def test_compressed_log_reads_like_the_plain_one(self):
        import gzip
        plain = self.d / 'p-umd.log'
        umd(plain, int(40.0 * 98) + 1, 98.0)
        want = T.umd_presents(str(plain))
        packed = self.d / 'z-umd.log'
        with open(plain, 'rb') as src, gzip.open(str(packed) + '.gz', 'wb') as dst:
            dst.write(src.read())
        self.assertEqual(T.umd_presents(str(packed)), want, 'PATH missing, PATH.gz present')
        self.assertEqual(T.umd_presents(str(packed) + '.gz'), want, 'gz named directly')
        self.assertTrue(T.log_exists(str(packed)))
        with self.assertRaises(FileNotFoundError):
            T.umd_presents(str(self.d / 'absent-umd.log'))

    @unittest.skipUnless(T.log_exists(str(EXPS / 'EXP3042-d1a/evidence/gate/gm-gm3042p1/gm3042p1-umd.log')) and
                         T.log_exists(str(EXPS / 'EXP3037-c84/evidence/gate/gm-gm3037pon/gm3037pon-umd.log')),
                         'evidence not on host')
    def test_real_standing_reference_and_c2_on(self):
        g = EXPS / 'EXP3042-d1a/evidence/gate'
        r = [T.umd_presents(str(g / f'gm-gm3042{a}/gm3042{a}-umd.log'))[1] for a in ('p1', 'p2')]
        self.assertEqual([round(x, 3) for x in r], [47.6, 47.567])
        self.assertAlmostEqual(T.REF_PPS_3022, sum(r) / 2, places=2)
        a = lambda n, g=g, x='3042': (n, str(g / f'kmd-receipts-gm{x}{n}-pre.txt'), str(g / f'kmd-receipts-gm{x}{n}-post.txt'),
                                      str(g / f'gm-gm{x}{n}/gm{x}{n}-umd.log'))
        v, out = self.run_verdict(T.REF_PPS_3022, a('p1'), a('p2'))
        self.assertEqual(v, 'PASS', out)
        self.assertIn('DISPLAYED_ARM p1 presents 4148 flips 4027 flips_per_present 97.1 %', out)
        g = EXPS / 'EXP3037-c84/evidence/gate'
        v, out = self.run_verdict(T.REF_PPS_3022, a('poff', g, '3037'), a('pon', g, '3037'))
        self.assertEqual(v, 'FAIL', out)
        self.assertIn('perf_window_presents_per_s 29.68 vs ref 47.58 (-37.6 %) -> FAIL', out)


if __name__ == '__main__':
    unittest.main()
