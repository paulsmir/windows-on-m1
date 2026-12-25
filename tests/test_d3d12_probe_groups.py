"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

run_named of the D3D12 probe finds the steps of a group by index and count in
named_steps. A step inserted before or inside a group would shift it: the bench
line AGX_D3D12_N3124 or AGX_D3D12_PLANES would then judge other steps.
"""
import re
import unittest
from pathlib import Path

PROBE = Path(__file__).resolve().parents[1] / 'drivers/apple-agx/windows/icd/agx_d3d12_probe.c'
GROUPS = {'N3124': ('INT64', 'RRGNDEP', 8), 'PLANES': ('SREFCOPY', 'PLVIEW', 6),
          'SAMPOS': ('SPCOVER', 'RRMODEZS', 5)}


class ProbeGroups(unittest.TestCase):
    def test_groups_start_and_end_at_their_steps(self):
        text = PROBE.read_text()
        table = re.search(r'\} named_steps\[\] = \{(.*?)\};', text, re.S).group(1)
        names = re.findall(r'\{"(\w+)",', re.sub(r'/\*.*?\*/', '', table, flags=re.S))
        self.assertEqual(len(names), len(set(names)))
        groups = {name: (int(first), int(count)) for name, first, count in re.findall(
            r'\{"(\w+)", (\d+), (\d+)\}', re.search(r'\} groups\[\] = \{(.*)\};', text).group(1))}
        for group, (first, last, count) in GROUPS.items():
            start, number = groups[group]
            self.assertEqual((names[start], names[start + number - 1], number), (first, last, count), group)


if __name__ == '__main__':
    unittest.main()
