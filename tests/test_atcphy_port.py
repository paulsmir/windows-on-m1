#!/usr/bin/env python3
"""The PHY code of the port driver does exactly what m1n1's tested version does."""
import hashlib
import importlib.util
import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('import_atcphy', ROOT / 'tools/usb/import_atcphy.py')
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)


class AtcPhyPort(unittest.TestCase):
    def test_same_register_accesses_as_m1n1(self):
        want = json.loads(tool.FIXTURE.read_text())
        text = tool.run_trace([tool.PHY / 'atcphy.c'], tool.PHY,
                              ['-std=c11', '-Wall', '-Wextra', '-Wpedantic', '-Werror',
                               '-Wno-gnu-zero-variadic-macro-arguments'])
        self.assertEqual(text.count('\n'), want['lines'])
        self.assertEqual(hashlib.sha256(text.encode()).hexdigest(), want['sha256'])
        # The machine table must promise at least the registers that are used.
        used = [0] * 5
        for line in text.splitlines():
            if line[0] in 'RW':
                address = int(line.split()[1], 16)
                block = (address >> 28) - 1
                used[block] = max(used[block], (address & 0xfffffff) + 4)
        table = (tool.ROOT / 'drivers/apple-typec/hw/atc_table.c').read_text()
        for block, name in enumerate(('Core', 'Axi', 'Usb2', 'Pipe', 'Dp')):
            name = 'AtcTablePipe' if name == 'Pipe' else 'AtcTablePhy' + name
            minimum = int(re.search(r'\[%s\] = (0x[0-9a-f]+)' % name, table).group(1), 16)
            if name != 'AtcTablePhyAxi':  # only tunables, which are checked one by one
                self.assertEqual(minimum, used[block], (name, hex(used[block])))


if __name__ == '__main__':
    unittest.main()
