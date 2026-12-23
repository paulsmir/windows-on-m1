#!/usr/bin/env python3
"""A compile of our own compiler as a variant file (AGXR version 2, drivers/apple-agx/mesa/winsys/agx_win32_shader_replace.h)
for the in-run variant switch (agx_win32_shader_ab.h).

Usage: agx_ab_blob.py FIXTURE CAPTURE ROOT_VIEWS OUT.agxr [NAME=VALUE ...] [--declare-gprs=N]
FIXTURE  tests/dxil_agx_cost_fixture.c built from the source under test; CAPTURE the shader's captured DXIL;
ROOT_VIEWS "<uav mask>,<cbv mask>" of the measure-d3d12-root-views receipt; NAME=VALUE compiler switches for this compile.
--declare-gprs raises the declared register count only (an occupancy control); it may not lower it.
Prints the file's sha256 and what the measure-d3d12-ab-variant receipt must show (registers, code bytes, fnv).
"""
import hashlib
import os
import re
import struct
import subprocess
import sys
import tempfile

FIELDS = ('binary', 'preamble_offset', 'main_offset', 'main_size', 'has_preamble', 'nr_gprs', 'nr_preamble_gprs', 'push_count',
          'rodata_offset', 'rodata_base', 'rodata_size_16', 'scratch', 'preamble_scratch', 'texture_states', 'sampler_states')


def fnv(data):
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xffffffff
    return h


def ranges_hash(line):
    """agx_win32_replace_range over the fixture's PUSH line: the uniform ranges the driver loads."""
    words = [int(x) for r in re.findall(r'\d+:\d+:\d+:\d+', line) for x in r.split(':')]
    return fnv(struct.pack('<%dI' % len(words), *words))


def pack(part, code):
    """The version 2 file of one part; refuses a part the driver's parser would refuse for a reason known here."""
    missing = [f for f in FIELDS if f not in part]
    if missing:
        raise ValueError('PART line lacks %s' % ', '.join(missing))
    if len(code) != part['binary'] or not part['has_preamble']:
        raise ValueError('binary size differs from the PART line, or no preamble')
    head = struct.pack('<4s15I', b'AGXR', 2, part['preamble_offset'], part['main_offset'], part['nr_gprs'],
                       part['nr_preamble_gprs'], part['push_count'], len(code), part['main_size'], part['scratch'],
                       part['preamble_scratch'], part['rodata_base'], part['rodata_offset'], part['rodata_size_16'],
                       part['texture_states'] | part['sampler_states'] << 16, part.get('ranges', 0))
    return head + code


def compile_part(fixture, capture, views, switches):
    env = {k: v for k, v in os.environ.items() if not k.startswith('APPLE_AGX_')}
    env.update(switches)
    with tempfile.TemporaryDirectory() as d:
        out = os.path.join(d, 'part.bin')
        r = subprocess.run([fixture, capture, '--production', '--root-views=' + views, '--soft-fault-loads', '--print-part',
                            '--emit-part=' + out], env=env, capture_output=True, text=True, timeout=600)
        if r.returncode:
            raise SystemExit('AB_BLOB_FAIL compile: ' + r.stderr[-1500:])
        line = [l for l in r.stdout.splitlines() if l.startswith('PART ')]
        cost = [l for l in r.stdout.splitlines() if l.startswith('COST ')]
        if len(line) != 1 or len(cost) != 1:
            raise SystemExit('AB_BLOB_FAIL no single PART / COST line')
        part = {k: int(v) for k, v in re.findall(r'(\w+) (\d+)', line[0][5:])}
        push = [l for l in r.stdout.splitlines() if l.startswith('PUSH ')]
        if len(push) == 1:  # a file without the hash is still taken, on the push count and the constants' place alone
            part['ranges'] = ranges_hash(push[0])
        with open(out, 'rb') as f:
            return part, f.read(), cost[0]


def main(argv):
    opts = [a for a in argv if a.startswith('--')]
    words = [a for a in argv if not a.startswith('--') and re.match(r'APPLE_AGX_\w+=', a)]
    args = [a for a in argv if a not in opts and a not in words]
    if len(args) != 4 or any(not o.startswith('--declare-gprs=') for o in opts):
        raise SystemExit(__doc__)
    part, code, cost = compile_part(args[0], args[1], args[2], dict(w.split('=', 1) for w in words))
    for o in opts:
        declared = int(o.split('=')[1])
        if declared < part['nr_gprs'] or declared > 256:
            raise SystemExit('AB_BLOB_FAIL --declare-gprs below the used count %d or above 256' % part['nr_gprs'])
        part['nr_gprs'] = declared
    data = pack(part, code)
    with open(args[3], 'wb') as f:
        f.write(data)
    print('AB_BLOB', os.path.basename(args[3]), 'sha256', hashlib.sha256(data).hexdigest(), 'registers %08x code %08x fnv %08x'
          % (part['nr_gprs'], len(code), fnv(code)), '|', cost)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
