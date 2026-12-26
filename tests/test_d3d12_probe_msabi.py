"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The probe steps GATHER, MSARRAY and CENTROID exist to fail when an AGX instruction field loses its top bit (signed
enum bit-field, EXP1848). That needs shaders that reach those values: gather components 2 and 3 with every kind of
offset, a 2D MS array load and a centroid input. The compiled shaders are read, so a stale header fails too.
"""
from pathlib import Path
import re
import struct
import unittest

ICD = Path(__file__).resolve().parents[1] / 'drivers/apple-agx/windows/icd'


def tokens(name):
    text = (ICD / ('agx_d3d12_probe_msabi_%s.h' % name)).read_text()
    text = text[text.index('#endif'):]
    data = bytes(int(x) for x in re.findall(r'\b\d+\b', text[text.index('{'):text.rindex('}')]))
    assert data[:4] == b'DXBC'
    for at in struct.unpack_from('<%dI' % struct.unpack_from('<I', data, 28)[0], data, 32):
        if data[at:at + 4] in (b'SHEX', b'SHDR'):
            words = struct.unpack_from('<%dI' % (struct.unpack_from('<I', data, at + 4)[0] // 4), data, at + 8)
            return words
    raise AssertionError('no shader chunk')


def instructions(name):
    words, at = tokens(name), 2
    while at < len(words):
        length = words[at + 1] if words[at] & 0x7ff == 53 else words[at] >> 24 & 0x7f
        yield words[at] & 0x7ff, words[at:at + length]
        at += length


class ProbeMsAbi(unittest.TestCase):
    def test_registered_named_steps_only(self):
        probe = (ICD / 'agx_d3d12_probe.c').read_text()
        for step in ('GATHER', 'MSARRAY', 'CENTROID'):
            self.assertIn('{"%s", step_%s}' % (step, step.lower()), probe)
            self.assertNotIn('run_isolated(adapter, "%s"' % step, probe)

    def test_gather_uses_every_component_and_variant(self):
        gather4, gather4_c, gather4_po, gather4_po_c = 109, 126, 127, 128
        seen = {}
        for op, words in instructions('cs_gather'):
            if op in (gather4, gather4_c, gather4_po, gather4_po_c):
                # the sampler operand (s#) carries the component in its select-one swizzle
                sampler = next(w for w in words[1:] if (w >> 12 & 0xff) == 6 and (w >> 20 & 3) == 1)
                seen.setdefault((op, bool(words[0] >> 31 and words[1] & 0x3f == 1 and words[1] >> 9 & 0xfff)), set()).add(sampler >> 4 & 3)
        self.assertEqual(seen[gather4, False], {0, 1, 2, 3})
        self.assertEqual(seen[gather4, True], {0, 1, 2, 3})
        self.assertEqual(seen[gather4_po, False], {0, 1, 2, 3})
        for compare in ((gather4_c, False), (gather4_c, True), (gather4_po_c, False)):
            self.assertIn(compare, seen)

    def test_msarray_and_centroid_reach_their_values(self):
        self.assertIn(9, [w[0] >> 11 & 0x1f for op, w in instructions('cs_msarray') if op == 88])  # texture2dmsarray
        modes = {w[0] >> 11 & 0xf for op, w in instructions('ps_edge') if op == 98}  # dcl_input_ps
        self.assertEqual(modes, {2, 3})  # linear, linear centroid


if __name__ == '__main__':
    unittest.main()
