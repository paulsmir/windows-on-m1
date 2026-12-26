#!/usr/bin/env python3
"""Port of m1n1's ATC PHY code for the USB-C port driver.

  import_atcphy.py write <m1n1/src>   writes drivers/apple-typec/phy/atcphy.{c,h} and _api.inc
  import_atcphy.py trace <m1n1/src>   records the register accesses of the original

The port only renames what the Windows compiler refuses.  The recorded trace is
the proof that nothing else changed: tests/test_atcphy_port.py runs the port
through the same mode changes and compares.
"""
import hashlib
import json
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PHY = ROOT / 'drivers' / 'apple-typec' / 'phy'
FIXTURE = ROOT / 'tests' / 'fixtures' / 'apple-typec' / 'phy-trace.json'
TRACE = ROOT / 'tests' / 'atcphy_trace.c'
FILES = ('atcphy.c', 'atcphy.h', 'atcphy_api.inc')

RULES = {
    'atcphy.c': [
        (r'void __iomem \*', 'atcphy_reg_t *'),
        (r'\bfallthrough;', 'fallthrough; /* FALLTHROUGH */'),
        (r'\b(mask32|set32|clear32)\(', r'atcphy_\1('),
    ],
    'atcphy.h': [
        (r'#ifdef ATCPHY_HOST_TEST\n(.*?)#else\n#include "types.h"\n#endif\n', r'\1'),
    ],
    'atcphy_api.inc': [
        (r'\bcalloc\(1, sizeof\(\*o\)\)', 'atcphy_allocate(sizeof(*o))'),
        (r'\bfree\(dev\)', 'atcphy_free(dev)'),
        (r'= \(void \*\)\(uintptr_t\)', '= (atcphy_reg_t *)(uintptr_t)'),
        (r'\b(set32|clear32)\(', r'atcphy_\1('),
    ],
}


def port(name, text):
    for pattern, new in RULES[name]:
        text, n = re.subn(pattern, new, text, flags=re.S)
        assert n, (name, pattern)
    return text


def run_trace(files, include, flags):
    """Returns the access list of one build as text."""
    with tempfile.TemporaryDirectory() as d:
        exe = Path(d) / 'trace'
        subprocess.run(['cc', '-O1', '-g', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', '-I', str(include), *flags,
                        '-o', str(exe), str(TRACE), *map(str, files)], check=True)
        out = Path(d) / 'out'
        subprocess.run([str(exe), str(out)], check=True, stdout=subprocess.DEVNULL)
        return out.read_text()


def main():
    what, src = sys.argv[1], Path(sys.argv[2])
    hashes = {n: hashlib.sha256((src / n).read_bytes()).hexdigest() for n in FILES}
    if what == 'write':
        for name in FILES:
            (PHY / name).write_text(port(name, (src / name).read_text()))
        return
    assert what == 'trace'
    text = run_trace([src / 'atcphy.c'], src,
                     ['-std=gnu11', '-DATCPHY_HOST_TEST', '-DORIGINAL', '-w'])
    FIXTURE.write_text(json.dumps({
        'source': 'm1n1 src at ' + subprocess.run(
            ['git', '-C', str(src), 'rev-parse', 'HEAD'], check=True, capture_output=True,
            text=True).stdout.strip(),
        'files': hashes,
        'lines': text.count('\n'),
        'sha256': hashlib.sha256(text.encode()).hexdigest(),
    }, indent=1) + '\n')


if __name__ == '__main__':
    main()
