#!/usr/bin/env python3
"""Decode the B6 instruments: Wom1FwPower (apple_agx_fw_power_count.h, v2 144 bytes) and Wom1ComputeStats
(apple_agx_compute_stats.h, 48 bytes).

Usage: decode_b6_receipts.py <kmd-receipts.txt | Wom1FwPower.bin | Wom1ComputeStats.bin> ...
A kmd-receipts text dump holds '<Name> <hex>' lines; the last line of each name wins.
"""
import struct
import sys

FW_POWER = struct.Struct('<2I13Q8I')
COMPUTE_STATS = struct.Struct('<10IQ')
assert FW_POWER.size == 144 and COMPUTE_STATS.size == 48
MODES = {0: 'private', 1: 'global', 2: 'refused'}


def fw_power(blob):
    v = FW_POWER.unpack_from(blob)
    names = ('version bytes calls scanned failures overflows power_on power_off power_state power_state_off '
             'off_time_sum on_time_sum last_off_time last_on_time utilization').split()
    d = dict(zip(names, v[:15]))
    d['util_last'] = list(v[15:19])
    d['util_nonzero'] = list(v[19:23])
    total = d['off_time_sum'] + d['on_time_sum']
    d['gated_fraction'] = round(d['off_time_sum'] / total, 4) if total else None
    return d


def compute_stats(blob):
    v = COMPUTE_STATS.unpack_from(blob)
    names = ('version bytes mode samples global_nonzero global_end private_nonzero private_end global_bytes '
             'private_bytes global_gpu_address').split()
    d = dict(zip(names, v))
    d['mode'] = MODES.get(d['mode'], d['mode'])
    d['private_reaches_stamp'] = d['private_end'] >= 0x180
    return d


def from_text(text):
    found = {}
    for line in text.splitlines():
        parts = line.split(None, 1)
        if len(parts) == 2 and parts[0] in ('Wom1FwPower', 'Wom1ComputeStats'):
            hexs = parts[1].replace(' ', '').replace('=', '').strip()
            try:
                found[parts[0]] = bytes.fromhex(hexs)
            except ValueError:
                pass
    return found


def decode_path(path):
    data = open(path, 'rb').read()
    if len(data) == FW_POWER.size:
        return {'Wom1FwPower': fw_power(data)}
    if len(data) == COMPUTE_STATS.size:
        return {'Wom1ComputeStats': compute_stats(data)}
    out = {}
    for name, blob in from_text(data.decode('utf-8', 'replace')).items():
        out[name] = fw_power(blob) if name == 'Wom1FwPower' else compute_stats(blob)
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    rc = 1
    for path in argv[1:]:
        for name, d in decode_path(path).items():
            rc = 0
            print(name + ' ' + ' '.join(f'{k}={v}' for k, v in d.items()))
    if rc:
        print('no Wom1FwPower / Wom1ComputeStats found')
    return rc


if __name__ == '__main__':
    sys.exit(main(sys.argv))
