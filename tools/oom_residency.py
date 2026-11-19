#!/usr/bin/env python3
"""Decode the OOM note U3/U8 receipt Wom1OomResidency (version 1, 56 bytes).

Input: a kmd-receipts-<tag>.txt file (one "<name> <hex>" line per binary
value of APPL0002's Device Parameters). Prints one line:
OOM_RESIDENCY out_ops= out_mib= in_ops= in_mib= replace_ops= replace_mib=
or OOM_RESIDENCY absent / OOM_RESIDENCY bad-<reason>.

U8 = out_* (VidMm paged segment-3 content out to system memory) and in_*.
U3 = replace_* (a segment-3 allocation placed again after an eviction);
compare with the UMD's measure-trim receipts (allocations the UMD evicted).
"""
import struct
import sys

NAME = 'Wom1OomResidency'
LAYOUT = '<II6q'


def decode(hexstr):
    data = bytes.fromhex(hexstr)
    if len(data) != struct.calcsize(LAYOUT):
        return None, 'bad-size-%d' % len(data)
    version, size, out_ops, out_b, in_ops, in_b, re_ops, re_b = struct.unpack(LAYOUT, data)
    if version != 1 or size != len(data):
        return None, 'bad-header-%d-%d' % (version, size)
    return {'out_ops': out_ops, 'out_bytes': out_b, 'in_ops': in_ops, 'in_bytes': in_b,
            'replace_ops': re_ops, 'replace_bytes': re_b}, None


def line(path):
    for raw in open(path, errors='replace'):
        parts = raw.split(' ', 1)
        if len(parts) == 2 and parts[0] == NAME:
            values, error = decode(parts[1].strip())
            if error:
                return 'OOM_RESIDENCY ' + error
            mib = lambda b: '%.1f' % (b / 1048576.0)
            return ('OOM_RESIDENCY out_ops=%d out_mib=%s in_ops=%d in_mib=%s replace_ops=%d replace_mib=%s' %
                    (values['out_ops'], mib(values['out_bytes']), values['in_ops'], mib(values['in_bytes']),
                     values['replace_ops'], mib(values['replace_bytes'])))
    return 'OOM_RESIDENCY absent'


if __name__ == '__main__':
    print(line(sys.argv[1]))
