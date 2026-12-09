#!/usr/bin/env python3
"""T5 (gpu-line-etw-provider-plan.md): the frame budget from an AppleAgx trace.

Usage: agx_etw_frame_budget.py DUMP.txt [--skip 0.3] [--csv frames.csv]
       agx_etw_frame_budget.py DUMP.txt --compare UMD.log [--skip 0.3]
       agx_etw_frame_budget.py DUMP.txt --compare-971 Wom1JobTiming971Hot.bin

DUMP.txt is the text dump of the ETL written by tools/agx_etl_dump (a TDH
reader on the builder; Learn names WPA, not tracerpt, as the TraceLogging
viewer). Format v1: the first line "AGX_ETL_DUMP 1", then one line per
event of the two AppleAgx providers:
    EVENT <provider-guid> <event-name> pid=<n> <Field>=<value> ...
with array fields as Name[i]=value (decimal).

JobDone (AppleAgx.Kmd) and FrameMark (AppleAgx.Umd, Kind 2 = present) are
turned into the UMD log rows agx_gpu_frame_breakdown.py reads, with the same
values the KMD puts in its completion record (AdmissionGpuCompletion
CaptureWindows): only UMD batches (JobInfo UMD_BATCH); kind from JobInfo;
SubmitQpc/CompleteQpc = Qpc[Submit]/Qpc[Complete]; a successful compute
job's firmware start/end = its block, a render's = the 3D pair, its TA
pair, its prelude = the block; a failed job carries no stamps; sequence =
the order of the UMD batches of all processes by completion (the ring's
sequence, so a foreign job shows as a gap). The breakdown's own parser and
timeline then produce every per-frame column; TVB rows do not exist here
(partials stay unknown).

Added per frame (row 3, T2 stamps; jobs without valid stamps are skipped,
irq_jobs counts the others), all on the QPC clock: irq_seen_ms (mailbox ISR
-> completion seen by the worker) = dpc_ms (ISR -> DPC) + wake_ms (DPC ->
seen), build_ms (BackendBefore -> BackendAfter: build and doorbell). The
firmware end -> ISR part stays inside detect_ms: the firmware-to-QPC offset
is known only relative to the fastest completion (EXP1112), so an absolute
interrupt latency cannot be read from these clocks.

--compare checks the K1 acceptance against a UMD measurement log of the
same run: the target process's fences must be the same set in both (over
the common completion range) with the same CompleteQpc (both come from the
slot: any difference is a clock or mapping error), the presents must pair
up within 1 ms (FrameMark and the present row come from one Present call),
and every per-window sum of ACCEPT_COLUMNS must agree within 1 % (or
0.01 ms). Exit 1 on a mismatch.
--compare-971 checks K1's receipt rule: every slot of a v5 Wom1JobTiming971
(Hot) snapshot of the same boot whose job had reached Notify must have a
JobDone with the same fence and equal values in every field the event copies
from the slot, except Flags and AheadRefusals (the depth-2 batch flag and the
chain refusal are written into a slot after its Notify, so a snapshot may
predate them; they are reported, not judged). Needs at least 32 such slots.
Exit 1 on a mismatch.
Exit 2: no "AGX_ETL_DUMP 1" header, a provider GUID that is not the
schema's, or an event whose field names differ from tools/agx_etw_schema.py.
"""
import argparse
import bisect
import csv
import json
import statistics
import sys

import agx_etw_schema as schema
import agx_gpu_frame_breakdown as breakdown

ACCEPT_COLUMNS = ('gpu_span_ms', 'c_work_exact_ms', 'rc_big_span_ms', 'rc_big_3d_ms',
                  'main_span_ms', 'main_3d_ms', 'r_small_span_ms', 'detect_ms', 'idle_ms')
ROW3 = ('irq_seen_ms', 'dpc_ms', 'wake_ms', 'build_ms')
FW_STAMP_3D, FW_STAMP_BLOCK = 1, 2
PHASE = {name: i for i, name in enumerate(schema.PHASES)}


class DumpError(Exception):
    pass


def read_dump(lines):
    """Return [(provider, event, pid, fields)] of AppleAgx events."""
    lines = iter(lines)
    if next(lines, '').strip() != 'AGX_ETL_DUMP 1':
        raise DumpError('not an AGX_ETL_DUMP 1 file')
    known = {schema.KMD_PROVIDER_GUID: {schema.JOB_DONE_EVENT: schema.JOB_DONE},
             schema.UMD_PROVIDER_GUID: {schema.FRAME_MARK_EVENT: schema.FRAME_MARK}}
    events = []
    for line in lines:
        parts = line.split()
        if not parts or parts[0] != 'EVENT':
            continue
        provider, name = parts[1].lower().strip('{}'), parts[2]
        if provider not in known:
            raise DumpError('unknown provider %s' % provider)
        meta = dict(p.split('=', 1) for p in parts[3:])
        pid = int(meta.pop('pid'))
        if name not in known[provider]:
            continue
        columns = schema.flat_columns(known[provider][name])
        if sorted(meta) != sorted(columns):
            raise DumpError('%s fields differ from the schema' % name)
        events.append((provider, name, pid, {k: int(v) for k, v in meta.items()}))
    providers = {e[0] for e in events}
    for guid in (schema.KMD_PROVIDER_GUID, schema.UMD_PROVIDER_GUID):
        if guid not in providers:
            raise DumpError('no events of provider %s' % guid)
    return events


def _line(tag, pid, qpc, words):
    return '%s hr=0x00000000 pid=%d tid=0 session=0 qpc=%d %s' % (
        tag, pid, qpc, ' '.join('%08x' % (w & 0xffffffff) for w in words))


def _u64(value):
    return [value & 0xffffffff, value >> 32]


def umd_rows(events):
    """The UMD log rows the dump stands for, plus per-sequence ETW extras."""
    jobs = [f for _, name, _, f in events if name == schema.JOB_DONE_EVENT
            and f['JobInfo'] & schema.JOB_INFO_UMD_BATCH]
    jobs.sort(key=lambda f: (f['Qpc[%d]' % PHASE['Complete']], f['Fence']))
    rows, extras = [], {}
    for seq, f in enumerate(jobs, 1):
        pid, hz = f['ProcessId'], f['QpcFrequency']
        sub, cmp = f['Qpc[%d]' % PHASE['Submit']], f['Qpc[%d]' % PHASE['Complete']]
        compute = bool(f['JobInfo'] & schema.JOB_INFO_COMPUTE)
        ok = f['Completion'] == 0
        start = end = ta_start = ta_end = p_start = p_end = 0
        if ok and compute and f['FirmwareStamps'] & FW_STAMP_BLOCK:
            start, end = f['FwBlockStart'], f['FwBlockEnd']
        if ok and not compute:
            if f['FirmwareStamps'] & FW_STAMP_3D:
                start, end = f['FwStamp3dStart'], f['FwStamp3dEnd']
            ta_start, ta_end = f['FwTaStart'], f['FwTaEnd']
            if f['FirmwareStamps'] & FW_STAMP_BLOCK:
                p_start, p_end = f['FwBlockStart'], f['FwBlockEnd']
        kind = breakdown.COMPUTE if compute else breakdown.RENDER
        rows.append(_line('measure-gpu-completion', pid, cmp,
                          _u64(seq) + [0, 0, f['Fence'], kind, 0 if ok else 1] +
                          _u64(sub) + _u64(cmp) + _u64(hz)))
        rows.append(_line('measure-gpu-stages', pid, cmp,
                          _u64(seq) + _u64(start) + _u64(end) + _u64(ta_start) + _u64(ta_end)))
        if p_end:
            rows.append(_line('measure-gpu-prelude', pid, cmp,
                              _u64(seq) + _u64(p_start) + _u64(p_end)))
        extras[seq] = f
    for _, name, pid, f in events:
        if name == schema.FRAME_MARK_EVENT and f['Kind'] == schema.FRAME_KIND_PRESENT:
            rows.append(_line('measure-d3d12-present', pid, f['Qpc'], [0] * 9))
    return rows, extras


def _row3(f, hz):
    """Row-3 split of one job; None without valid interrupt stamps."""
    ms = lambda a, b: (b - a) * 1e3 / hz
    isr, dpc = f['IsrQpc'], f['DpcQpc']
    cmp = f['Qpc[%d]' % PHASE['Complete']]
    before, after = f['Qpc[%d]' % PHASE['BackendBefore']], f['Qpc[%d]' % PHASE['BackendAfter']]
    if not isr or not dpc or not before or not before <= after or not isr <= dpc <= cmp:
        return None
    return dict(irq_seen_ms=ms(isr, cmp), dpc_ms=ms(isr, dpc), wake_ms=ms(dpc, cmp),
                build_ms=ms(before, after))


def analyze(events, skip=0.3):
    rows, extras = umd_rows(events)
    pid, hz, jobs, presents = breakdown.parse(rows)
    breakdown.timeline(jobs, hz)
    by_cmp = sorted(jobs, key=lambda j: j['cmp'])
    keys = [j['cmp'] for j in by_cmp]
    first = int(len(presents) * skip)
    frames = []
    for a, b in zip(presents[first:-1], presents[first + 1:]):
        js = by_cmp[bisect.bisect_left(keys, a):bisect.bisect_left(keys, b)]
        if not js:
            continue
        out = breakdown.frame(js, (b - a) * 1e3 / hz, hz)
        out['present_qpc'] = a
        split = [r for r in (_row3(extras[j['seq']], hz) for j in js) if r]
        for column in ROW3:
            out[column] = sum(r[column] for r in split)
        out['irq_jobs'] = len(split)
        frames.append(out)
    summary = dict(pid=pid, qpc_hz=hz, jobs=len(jobs), frames=len(frames),
                   failed_jobs=sum(1 for j in jobs if j['status']),
                   source='ETW JobDone/FrameMark')
    if frames:
        summary['median'] = {k: statistics.median(f[k] for f in frames)
                             for k in frames[0] if k != 'present_qpc'}
    return frames, summary, rows


def _fences(rows, pid):
    out = {}
    for line in rows:
        if not line.startswith('measure-gpu-completion'):
            continue
        fields = line.split()
        meta = dict(f.split('=', 1) for f in fields[1:] if '=' in f)
        words = [int(x, 16) for x in fields[1:] if '=' not in x]
        if len(words) == 13 and int(meta['pid']) == pid:
            out[words[4]] = breakdown.u64(words, 9)
    return out


def compare(events, umd_lines, skip=0.3):
    """K1 acceptance: (ok, report)."""
    frames, summary, rows = analyze(events, skip)
    umd_lines = [line for line in umd_lines
                 if line.startswith(('measure-gpu-', 'measure-d3d12-present'))]
    ref_frames, ref = breakdown.analyze(umd_lines, skip)
    report = dict(pid=summary['pid'], umd_pid=ref['pid'], frames=len(frames),
                  umd_frames=len(ref_frames), problems=[])
    if summary['pid'] != ref['pid']:
        report['problems'].append('target process differs')
        return False, report
    etw, umd = _fences(rows, summary['pid']), _fences(umd_lines, ref['pid'])
    lo, hi = max(min(etw.values()), min(umd.values())), min(max(etw.values()), max(umd.values()))
    etw_set = {f for f, c in etw.items() if lo <= c <= hi}
    umd_set = {f for f, c in umd.items() if lo <= c <= hi}
    if etw_set != umd_set:
        report['problems'].append('fences differ: %d only in ETW, %d only in the UMD log' % (
            len(etw_set - umd_set), len(umd_set - etw_set)))
    moved = sum(1 for f in etw_set & umd_set if etw[f] != umd[f])
    if moved:
        report['problems'].append('%d fences with a different CompleteQpc' % moved)
    hz = summary['qpc_hz']
    etw_presents = breakdown.parse(rows)[3]
    umd_presents = breakdown.parse(umd_lines)[3]
    if len(etw_presents) != len(umd_presents):
        report['problems'].append('present count %d != %d' % (len(etw_presents), len(umd_presents)))
    elif any(abs(a - b) > hz // 1000 for a, b in zip(etw_presents, umd_presents)):
        report['problems'].append('presents more than 1 ms apart')
    if len(frames) != len(ref_frames):
        report['problems'].append('frame count %d != %d' % (len(frames), len(ref_frames)))
    else:
        window = {}
        for column in ACCEPT_COLUMNS:
            a = sum(f[column] for f in frames)
            b = sum(f[column] for f in ref_frames)
            window[column] = (a, b)
            if abs(a - b) > max(0.01 * abs(b), 0.01):
                report['problems'].append('%s %.3f != %.3f ms' % (column, a, b))
        report['window'] = window
    return not report['problems'], report


SLOT_LATE = ('Flags', 'AheadRefusals')
MIN_971_SLOTS = 32


def _slot_fields(fields):
    """JobDone field names of one v5 slot tuple (KMD_SLOT_V5 order)."""
    out = dict(Fence=fields[0], ProcessId=fields[1], DmaBytes=fields[2], DelayCount=fields[3],
               ContextToken=fields[4], TargetBytes=fields[5], FwTaStart=fields[18],
               FwTaEnd=fields[19], FwPstate3dStart=fields[20], FwPstate3dEnd=fields[21],
               FirmwareValid=fields[22], CpuBuild=fields[24], CpuComplete=fields[25],
               Flags=fields[26], AheadRefusals=fields[27], FwStamp3dStart=fields[41],
               FwStamp3dEnd=fields[42], FwBlockStart=fields[43], FwBlockEnd=fields[44],
               FirmwareStamps=fields[45])
    for i in range(len(schema.PHASES)):
        out['Qpc[%d]' % i] = fields[6 + i]
    for i in range(len(schema.SUBS)):
        out['Sub[%d]' % i] = fields[28 + i]
    return out


def compare_971(events, data):
    """K1 receipt rule: (ok, report)."""
    version, size, _, _, hz, _ = breakdown.KMD_HEADER.unpack_from(data, 0)
    layout = breakdown.KMD_SLOT_V5
    if version != 5 or size != breakdown.KMD_HEADER.size + breakdown.KMD_SLOTS * layout.size \
            or len(data) < size:
        raise DumpError('not a v5 Wom1JobTiming971 snapshot')
    done = {f['Fence']: f for _, name, _, f in events if name == schema.JOB_DONE_EVENT}
    notify = 6 + PHASE['Notify']  # Qpc[Notify] in the slot tuple
    report = dict(slots=0, matched=0, missing=[], differ={}, late_differ={}, problems=[])
    for i in range(breakdown.KMD_SLOTS):
        fields = layout.unpack_from(data, breakdown.KMD_HEADER.size + i * layout.size)
        if not fields[0] or not fields[notify]:
            continue
        report['slots'] += 1
        slot = _slot_fields(fields)
        event = done.get(slot['Fence'])
        if event is None:
            report['missing'].append(slot['Fence'])
            continue
        if event['QpcFrequency'] != hz:
            report['problems'].append('fence %d QpcFrequency %d != %d' % (
                slot['Fence'], event['QpcFrequency'], hz))
        bad = [k for k, v in slot.items() if k not in SLOT_LATE and event[k] != v]
        late = [k for k in SLOT_LATE if event[k] != slot[k]]
        if bad:
            report['differ'][slot['Fence']] = bad
        else:
            report['matched'] += 1
        if late:
            report['late_differ'][slot['Fence']] = late
    if report['slots'] < MIN_971_SLOTS:
        report['problems'].append('only %d finished slots' % report['slots'])
    if report['missing']:
        report['problems'].append('%d slots without a JobDone' % len(report['missing']))
    if report['differ']:
        report['problems'].append('%d slots differ' % len(report['differ']))
    return not report['problems'], report


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('dump')
    parser.add_argument('--skip', type=float, default=0.3)
    parser.add_argument('--csv')
    parser.add_argument('--compare', help='a UMD measurement log of the same run (K1)')
    parser.add_argument('--compare-971', help='a v5 Wom1JobTiming971(Hot) snapshot of the same boot (K1)')
    args = parser.parse_args()
    try:
        with open(args.dump, errors='ignore') as handle:
            events = read_dump(handle)
    except DumpError as error:
        print('agx_etw_frame_budget: %s' % error, file=sys.stderr)
        return 2
    if args.compare_971:
        with open(args.compare_971, 'rb') as handle:
            try:
                ok, report = compare_971(events, handle.read())
            except DumpError as error:
                print('agx_etw_frame_budget: %s' % error, file=sys.stderr)
                return 2
        print(json.dumps(report, indent=1, default=str))
        print('ETW_971_MATCH' if ok else 'ETW_971_MISMATCH')
        return 0 if ok else 1
    if args.compare:
        with open(args.compare, errors='ignore') as handle:
            ok, report = compare(events, handle.readlines(), args.skip)
        print(json.dumps(report, indent=1))
        print('ETW_MATCH' if ok else 'ETW_MISMATCH')
        return 0 if ok else 1
    frames, summary, _ = analyze(events, args.skip)
    if args.csv and frames:
        with open(args.csv, 'w', newline='') as out:
            writer = csv.DictWriter(out, fieldnames=list(frames[0]))
            writer.writeheader()
            writer.writerows(frames)
    print(json.dumps(summary, indent=1))
    return 0


if __name__ == '__main__':
    sys.exit(main())
