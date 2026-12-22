#!/usr/bin/env python3
"""T5 (gpu-line-etw-provider-plan.md): the frame budget from an AppleAgx trace.

Usage: agx_etw_frame_budget.py DUMP.txt [--skip 0.3] [--csv frames.csv]
       agx_etw_frame_budget.py DUMP.txt --compare UMD.log [--skip 0.3]
       agx_etw_frame_budget.py DUMP.txt --compare-971 Wom1JobTiming971Hot.bin
       agx_etw_frame_budget.py DUMP.txt --dispatches dispatches.csv [--skip 0.3]
       agx_etw_frame_budget.py DUMP.txt --join-check
       agx_etw_frame_budget.py SPLIT.txt --group-table ours.csv --calibrate UNSPLIT.txt \
           --groups C0=134,C2=44,C4=1,C6=6 [--window 14 84]

DUMP.txt (or DUMP.txt.gz) is the text dump of the ETL written by tools/agx_etl_dump (a TDH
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
--dispatches (T8, the per-dispatch table for line 2's macOS D1 split): one
row per Dispatch event of the target process (shader hash, groups, threads,
indirect, split) with frame and position by QPC between its presents. A
dispatch of the every-dispatch arm (Split 1) is timed by the one compute UMD
batch JobDone whose submit QPC lies between it and the next dispatch:
firmware block end - start (the exact compute time); none or several such
jobs, a failed job or no block stamp leave it untimed (counted by reason,
never guessed). The JSON gives per-position medians over the frames of the
most common shader sequence, per-shader sums per frame, and the median
per-frame sum of timed dispatches (calibration against the unsplit run's
c_work_exact_ms).
--group-table OUT.csv (the join to line 2's EXP3161 Table B; see
tools/agx_dispatch_join.py) keys the split-arm run like the Apple table:
- Compute runs are the segments between render jobs that hold compute work.
  --groups C0=134,C2=44,C4=1,C6=6 merges consecutive runs into the named
  groups by dispatch count; the counts must tile exactly.
- A dispatch's position is its index in its group.
- Own ms is the per-dispatch mean over the frames of the window (--window,
  default 14 84 s, the EXP3161 window, after --anchor: gap = agx_gm_perf.py's
  present after the last >= 1 s gap in the first 60 s, the default; first =
  the first present). Only frames
  with the most common (runs, shader, kind, grid) signature count, and only
  if every dispatch is timed: a frame with an unsplit, untimed or two-job
  dispatch is dropped whole.
- cal_prop_ms is EXP3161's proportional calibration with our compute run as
  the unit: own x (unsplit-run run ms / split-run run ms). --calibrate names
  the unsplit run of the same boot. Its runs are cut at render jobs too, and
  it needs no Dispatch events. The split-run total also counts compute jobs
  no dispatch owns, as the Apple encoder total does.
Exit 2: no "AGX_ETL_DUMP 1" header, a provider GUID that is not the
schema's, or an event whose field names differ from tools/agx_etw_schema.py.
"""
import argparse
import bisect
import csv
import gzip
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


def open_dump(path):
    """A dump file, plain or gzip (python -m gzip on the builder: run C's dump is ~1 GB as text)."""
    if path.endswith('.gz'):
        return gzip.open(path, 'rt', errors='ignore')
    return open(path, errors='ignore')


def read_dump(lines):
    """Return [(provider, event, pid, fields)] of AppleAgx events."""
    lines = iter(lines)
    if next(lines, '').strip() != 'AGX_ETL_DUMP 1':
        raise DumpError('not an AGX_ETL_DUMP 1 file')
    known = {schema.KMD_PROVIDER_GUID: {schema.JOB_DONE_EVENT: schema.JOB_DONE},
             schema.UMD_PROVIDER_GUID: {schema.FRAME_MARK_EVENT: schema.FRAME_MARK,
                                        schema.DISPATCH_EVENT: schema.DISPATCH,
                                        schema.SUBMIT_EVENT: schema.SUBMIT}}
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


class JoinFailClosed(Exception):
    """The E4 Submit join cannot prove a 1:1 dispatch -> job mapping: main prints
    JOIN_FAIL_CLOSED <reason> and exits 3 (not a DumpError: no caller may absorb it)."""


JOIN_HRESULT_FAILED = 0x80000000
CAL_RATIO = 2.0             # an unsplit run within 0.5x..2x of its split run (calibration rotation)
JOIN_MIN_RENDER_PAIRS = 8   # the kind pattern must be able to tell offsets apart
JOIN_MAX_OFFSETS = 4096     # candidate offsets tried (renders of the KMD stream)
JOIN_MAX_IN_FLIGHT = 64     # unpaired ends: KMD head jobs stamped after the first UMD call,
                            # UMD tail submits called before the KMD's last completion


def _fail(reason, **detail):
    text = reason + ''.join(' %s=%s' % kv for kv in sorted(detail.items()))
    raise JoinFailClosed(text)


def submit_join(events, pid):
    """E4 (EXP3179 R5): the exact dispatch -> KMD job join of a keyword-0x3 run.

    The UMD writes one Submit event per pfnSubmitCommandCb call (RenderCBSequence,
    kernel context, kind, status, the last Dispatch Sequence recorded into a batch,
    the QPC before the call). VidSch hands the jobs of one context to the KMD in that order,
    so the context's successful batch submits and its UMD-batch JobDone events (in
    fence order) are one sequence seen twice. The join finds the single offset
    between them and proves it over the whole overlap; anything else fails closed:
    - a Sequence gap or repeat in a context's Submit stream (a lost UMD event);
    - a repeated JobDone fence, or fences not increasing in Submit order;
    - no offset, or more than one, under which every pair has the same kind
      (compute envelope <-> JobInfo COMPUTE) and the UMD call precedes the KMD
      Submit stamp; fewer than JOIN_MIN_RENDER_PAIRS render pairs (not decisive);
    - a UMD batch submit before the last paired one without a JobDone (a lost or
      merged job), or KMD jobs after the first pair without a UMD submit;
    - dispatches whose jobs lie in more than one context;
    - a split dispatch whose own job (the first batch submit with Recorded == its
      Sequence) is missing, earlier than its event, or not a compute envelope.
    A lost or extra KMD job shows only at the next render pair, so only pairs
    between the first and last matched render pair are joined (the rest count as
    unbracketed; a dispatch past the KMD trace counts as after_trace).
    Returns (by_dispatch {Sequence: JobDone}, umd_qpc {fence: UMD Qpc}, report)."""
    S = PHASE['Submit']
    submits, dispatches = {}, []
    for _, name, p, f in events:
        if p != pid:
            continue
        if name == schema.SUBMIT_EVENT:
            submits.setdefault(f['Context'], []).append(f)
        elif name == schema.DISPATCH_EVENT:
            dispatches.append(f)
    if not submits:
        _fail('no_submit_events')
    jobs = {}
    for _, name, _, f in events:
        if name == schema.JOB_DONE_EVENT and f['ProcessId'] == pid and f['JobInfo'] & schema.JOB_INFO_UMD_BATCH:
            jobs.setdefault(f['ContextToken'], []).append(f)
    report = dict(contexts={}, kmd_contexts=len(jobs))
    aligned = {}
    for ctx, subs in sorted(submits.items()):
        subs.sort(key=lambda f: (f['Qpc'], f['Sequence']))
        for a, b in zip(subs, subs[1:]):
            if b['Sequence'] != (a['Sequence'] + 1) & 0xffffffff:
                _fail('umd_sequence_gap', context=ctx, after=a['Sequence'], next=b['Sequence'])
        batch = [f for f in subs if f['Kind'] != schema.SUBMIT_KIND_TOUCH and
                 not f['Status'] & JOIN_HRESULT_FAILED]
        if not batch:
            continue
        hits = []
        for token, js in jobs.items():
            hit = _align(batch, js, S)
            if hit is not None:
                hits.append((token, hit))
        if len(hits) != 1:
            _fail('context_alignment', context=ctx, aligned_kmd_contexts=len(hits), batch_submits=len(batch))
        token, (offset, pairs, renders, tail, bracket) = hits[0]
        aligned[ctx] = (batch, jobs[token], offset, bracket)
        report['contexts'][ctx] = dict(kmd_context=token, batch_submits=len(batch), pairs=pairs,
                                       render_pairs=renders, kmd_head=offset, umd_tail=tail,
                                       bracketed=bracket[1] - bracket[0] + 1,
                                       touches=sum(1 for f in subs if f['Kind'] == schema.SUBMIT_KIND_TOUCH),
                                       failed=sum(1 for f in subs if f['Status'] & JOIN_HRESULT_FAILED))
    umd_qpc = {}
    for batch, js, offset, (first, last) in aligned.values():
        for i in range(first, last + 1):
            umd_qpc[js[i + offset]['Fence']] = batch[i]['Qpc']
    by_dispatch, ctx_of = {}, set()
    split = [d for d in dispatches if d['Split'] & schema.SPLIT_MODE == schema.SPLIT_ALL]
    owners = []
    for ctx, (batch, js, offset, _) in aligned.items():
        owners.extend((f['Recorded'], f['Qpc'], ctx, i) for i, f in enumerate(batch))
    owners.sort(key=lambda x: (x[0], x[1]))
    keys = [(o[0], o[1]) for o in owners]
    past_end = unbracketed = 0
    for d in sorted(split, key=lambda f: f['Sequence']):
        k = bisect.bisect_left(keys, (d['Sequence'], -1))
        if k == len(owners) or owners[k][0] != d['Sequence']:
            # its own job is the first submit naming it; none at the end: trace stopped
            if k == len(owners):
                past_end += 1
                continue
            _fail('dispatch_without_own_submit', sequence=d['Sequence'])
        _, qpc, ctx, i = owners[k]
        batch, js, offset, (first, last) = aligned[ctx]
        if batch[i]['Kind'] != schema.SUBMIT_KIND_COMPUTE:
            _fail('dispatch_submit_not_compute', sequence=d['Sequence'])
        if qpc < d['Qpc']:
            _fail('dispatch_submit_before_event', sequence=d['Sequence'])
        ctx_of.add(ctx)
        if i + offset >= len(js):
            past_end += 1
            continue
        if not first <= i <= last:
            # a lost or extra KMD job shows only at the next render pair: trust
            # only pairs between two matched render pairs
            unbracketed += 1
            continue
        by_dispatch[d['Sequence']] = js[i + offset]
    if len(ctx_of) > 1:
        _fail('dispatches_span_contexts', contexts=len(ctx_of))
    report.update(split_dispatches=len(split), joined=len(by_dispatch), after_trace=past_end,
                  unbracketed=unbracketed)
    return by_dispatch, umd_qpc, report


def _align(batch, js, S):
    """(offset, pairs, render pairs, unpaired UMD tail, (first, last) render pair
    index) of the single offset under which batch[i] <-> js[i + offset] holds over
    the whole overlap, or None."""
    fences = [f['Fence'] for f in js]
    if len(set(fences)) != len(fences):
        _fail('kmd_duplicate_fence', context=js[0]['ContextToken'])
    js.sort(key=lambda f: f['Fence'])
    sub = [f['Qpc[%d]' % S] for f in js]
    if any(b < a for a, b in zip(sub, sub[1:])):
        _fail('kmd_submit_order', context=js[0]['ContextToken'])
    ukind = [f['Kind'] == schema.SUBMIT_KIND_COMPUTE for f in batch]
    kkind = [bool(f['JobInfo'] & schema.JOB_INFO_COMPUTE) for f in js]
    urender = [i for i, c in enumerate(ukind) if not c]
    krender = [j for j, c in enumerate(kkind) if not c]
    if not urender:
        return None
    found = []
    for m in range(min(len(krender), JOIN_MAX_OFFSETS)):
        offset = krender[m] - urender[0]
        # agx-etw-start.ps1 starts the KMD session first and agx-etw-stop.ps1 stops it
        # first: unpaired KMD jobs may only lead (submitted before the UMD session),
        # unpaired UMD submits may only trail (completed after the KMD session)
        if offset < 0 or len(js) - offset > len(batch):
            continue
        # a leading KMD job the UMD session missed was called before its first submit:
        # only the jobs then in flight may carry a later Submit stamp
        if offset - min(offset, bisect.bisect_right(sub, batch[0]['Qpc'])) > JOIN_MAX_IN_FLIGHT:
            continue  # (sub is sorted: checked above)
        lo, hi = 0, len(js) - offset
        if hi <= 0:
            continue
        # renders first (cheap): the KMD renders from krender[m] on are exactly the UMD
        # renders of the overlap shifted by offset; then every pair, kind and causality
        if any(krender[m + t] != urender[t] + offset
               for t in range(min(16, len(urender), len(krender) - m))):
            continue
        want = urender[:bisect.bisect_left(urender, hi)]
        if len(krender) - m != len(want) or krender[m:] != [r + offset for r in want]:
            continue
        ok = all(ukind[i] == kkind[i + offset] and batch[i]['Qpc'] <= sub[i + offset] for i in range(lo, hi))
        if ok:
            renders = [i for i in range(lo, hi) if not ukind[i]]
            found.append((offset, hi - lo, len(renders), len(batch) - hi, (renders[0], renders[-1])))
    if len(found) > 1:
        _fail('ambiguous_offset', context=js[0]['ContextToken'], offsets=len(found))
    if not found:
        return None
    offset, pairs, renders, tail, _ = found[0]
    if renders < JOIN_MIN_RENDER_PAIRS:
        _fail('alignment_not_decisive', render_pairs=renders)
    # a trailing UMD submit called before the KMD's last completion should have one:
    # only the jobs still in flight then may lack it (16-entry window, Q20)
    last = max(f['Qpc[%d]' % PHASE['Complete']] for f in js)
    early = sum(1 for f in batch[pairs:] if f['Qpc'] < last)
    if early > JOIN_MAX_IN_FLIGHT:
        _fail('umd_submits_without_jobdone', count=early)
    return found[0]


def dispatch_table(events, skip=0.3):
    """T8: (rows, summary) of the per-dispatch table."""
    presents = {}
    for _, name, pid, f in events:
        if name == schema.FRAME_MARK_EVENT and f['Kind'] == schema.FRAME_KIND_PRESENT:
            presents.setdefault(pid, []).append(f['Qpc'])
    dispatches = {}
    for _, name, pid, f in events:
        if name == schema.DISPATCH_EVENT:
            dispatches.setdefault(pid, []).append(f)
    if not dispatches:
        raise DumpError('no Dispatch events (keyword 0x2 not enabled?)')
    pid = max(dispatches, key=lambda p: len(dispatches[p]))
    ds = sorted(dispatches[pid], key=lambda f: (f['Qpc'], f['Sequence']))
    jobs = sorted((f for _, name, _, f in events if name == schema.JOB_DONE_EVENT and
                   f['ProcessId'] == pid and f['JobInfo'] & schema.JOB_INFO_UMD_BATCH and
                   f['JobInfo'] & schema.JOB_INFO_COMPUTE),
                  key=lambda f: f['Qpc[%d]' % PHASE['Submit']])
    submits = [f['Qpc[%d]' % PHASE['Submit']] for f in jobs]
    # E4 dumps (schema 2): the exact Submit join, or JOIN_FAIL_CLOSED; schema 1
    # dumps keep the QPC-window join (EXP3179 R5: wrong once Submit lags)
    joined = None
    if any(name == schema.SUBMIT_EVENT and p == pid for _, name, p, _ in events):
        joined, _, join_report = submit_join(events, pid)
    marks = sorted(presents.get(pid, []))
    first = marks[int(len(marks) * skip)] if marks else 0
    reasons, rows = {}, []
    for i, d in enumerate(ds):
        row = dict(frame=bisect.bisect_right(marks, d['Qpc']) - 1, sequence=d['Sequence'],
                   shader_hash='%08x' % d['ShaderHash'],
                   groups='%dx%dx%d' % (d['GroupsX'], d['GroupsY'], d['GroupsZ']),
                   threads='%dx%dx%d' % (d['ThreadsX'], d['ThreadsY'], d['ThreadsZ']),
                   indirect=d['Indirect'], split=d['Split'], fence=None, gpu_ms=None, qpc=d['Qpc'])
        reason = None
        if d['Split'] & schema.SPLIT_MODE != schema.SPLIT_ALL:
            reason = 'not_split'
        elif joined is not None:
            job = joined.get(d['Sequence'])
            if job is None:
                reason = 'after_trace'
            else:
                row['fence'] = job['Fence']
                if job['Completion'] != 0:
                    reason = 'failed'
                elif not job['FirmwareStamps'] & FW_STAMP_BLOCK or job['FwBlockEnd'] < job['FwBlockStart']:
                    reason = 'no_block_stamp'
                else:
                    row['gpu_ms'] = (job['FwBlockEnd'] - job['FwBlockStart']) * 1e3 / job['QpcFrequency']
        else:
            end = ds[i + 1]['Qpc'] if i + 1 < len(ds) else None
            lo = bisect.bisect_left(submits, d['Qpc'])
            hi = bisect.bisect_left(submits, end) if end is not None else len(submits)
            if hi - lo != 1:
                reason = 'no_job' if hi == lo else 'several_jobs'
            else:
                job = jobs[lo]
                row['fence'] = job['Fence']
                if job['Completion'] != 0:
                    reason = 'failed'
                elif not job['FirmwareStamps'] & FW_STAMP_BLOCK or job['FwBlockEnd'] < job['FwBlockStart']:
                    reason = 'no_block_stamp'
                else:
                    row['gpu_ms'] = (job['FwBlockEnd'] - job['FwBlockStart']) * 1e3 / job['QpcFrequency']
        if reason:
            reasons[reason] = reasons.get(reason, 0) + 1
        rows.append(row)
    framed = {}
    for row in rows:
        if row['frame'] >= 0 and row['qpc'] >= first and row['frame'] < len(marks) - 1:
            framed.setdefault(row['frame'], []).append(row)
    for js in framed.values():
        for k, row in enumerate(js):
            row['position'] = k
    signatures = {}
    for js in framed.values():
        sig = tuple(r['shader_hash'] for r in js)
        signatures[sig] = signatures.get(sig, 0) + 1
    summary = dict(pid=pid, dispatches=len(rows),
                   timed=sum(1 for r in rows if r['gpu_ms'] is not None),
                   untimed=reasons, frames=len(framed),
                   join='submit' if joined is not None else 'qpc_window')
    if joined is not None:
        summary['join_report'] = join_report
    if signatures:
        sig = max(signatures, key=lambda s: (signatures[s], s))
        keep = [js for js in framed.values() if tuple(r['shader_hash'] for r in js) == sig]
        summary['signature_frames'] = len(keep)
        summary['dispatches_per_frame'] = len(sig)
        positions = []
        for k, h in enumerate(sig):
            times = [js[k]['gpu_ms'] for js in keep if js[k]['gpu_ms'] is not None]
            positions.append(dict(position=k, shader_hash=h, groups=keep[0][k]['groups'],
                                  threads=keep[0][k]['threads'], indirect=keep[0][k]['indirect'],
                                  timed_frames=len(times),
                                  gpu_ms=statistics.median(times) if times else None))
        summary['positions'] = positions
        per_shader = {}
        for js in keep:
            sums = {}
            for r in js:
                if r['gpu_ms'] is not None:
                    sums[r['shader_hash']] = sums.get(r['shader_hash'], 0.0) + r['gpu_ms']
            for h, v in sums.items():
                per_shader.setdefault(h, []).append(v)
        summary['per_shader_ms'] = {h: statistics.median(v) for h, v in sorted(per_shader.items())}
        frame_sums = [sum(r['gpu_ms'] for r in js if r['gpu_ms'] is not None) for js in keep]
        summary['frame_timed_sum_ms'] = statistics.median(frame_sums) if frame_sums else None
    return rows, summary


def _block_ms(job):
    """Firmware compute time of one ok job with a block stamp, else None."""
    if job['Completion'] != 0 or not job['FirmwareStamps'] & FW_STAMP_BLOCK \
            or job['FwBlockEnd'] < job['FwBlockStart']:
        return None
    return (job['FwBlockEnd'] - job['FwBlockStart']) * 1e3 / job['QpcFrequency']


def _target(events):
    """(pid, sorted present QPCs, frequency) of the process with the most presents."""
    presents = {}
    for _, name, pid, f in events:
        if name == schema.FRAME_MARK_EVENT and f['Kind'] == schema.FRAME_KIND_PRESENT:
            presents.setdefault(pid, []).append(f['Qpc'])
    if not presents:
        raise DumpError('no present FrameMark events')
    pid = max(presents, key=lambda p: len(presents[p]))
    hz = next((f['QpcFrequency'] for _, name, p, f in events
               if name == schema.JOB_DONE_EVENT and f['ProcessId'] == pid), 0)
    if not hz:
        raise DumpError('no JobDone events of the target process')
    return pid, sorted(presents[pid]), hz


def _check_complete(events, pid, marks):
    """A circular ETL that wrapped loses the run's start, and the window would then
    be anchored at the wrong first present. The UMD counters start at 1 when the
    provider is enabled in the process: present FrameMarks must be 1..n with no gap,
    Dispatch sequences must start at 1, and the first frame's jobs must be there."""
    seen = sorted(f['Present'] for _, name, p, f in events
                  if name == schema.FRAME_MARK_EVENT and p == pid and f['Kind'] == schema.FRAME_KIND_PRESENT)
    if seen[0] != 1 or seen != list(range(1, len(seen) + 1)):
        raise DumpError('present FrameMarks are not 1..%d (first %d): the UMD ETL wrapped or lost events'
                        % (len(seen), seen[0]))
    seqs = [f['Sequence'] for _, name, p, f in events if name == schema.DISPATCH_EVENT and p == pid]
    if seqs and min(seqs) != 1:
        raise DumpError('Dispatch sequences start at %d, not 1: the UMD ETL wrapped' % min(seqs))
    subs = [f['Qpc[%d]' % PHASE['Submit']] for _, name, _, f in events
            if name == schema.JOB_DONE_EVENT and f['ProcessId'] == pid]
    if len(marks) > 1 and min(subs) > marks[1]:
        raise DumpError('no JobDone before the second present: the KMD ETL wrapped')


def _anchor(marks, hz):
    """agx_gm_perf.py's anchor: the present after the last gap of at least 1 s within
    the first 60 s (the loading screen and shader-compile stalls end there; the
    benchmark camera is time-based from that point)."""
    anchor = marks[0]
    for a, b in zip(marks, marks[1:]):
        if a - marks[0] > 60 * hz:
            break
        if b - a >= hz:
            anchor = b
    return anchor


def _window_frames(marks, hz, window, skip, anchor='gap'):
    """Indices of frames [marks[i], marks[i+1]) inside the window (s after the anchor:
    'gap' = agx_gm_perf.py's, 'first' = the first present)."""
    if window is None:
        return list(range(int(len(marks) * skip), len(marks) - 1))
    t0 = _anchor(marks, hz) if anchor == 'gap' else marks[0]
    lo, hi = t0 + window[0] * hz, t0 + window[1] * hz
    return [i for i in range(len(marks) - 1) if lo <= marks[i] and marks[i + 1] <= hi]


def _frame_runs(timeline):
    """Split one frame's timeline [(qpc, kind, item)] (kind 'r' render job, 'c' compute
    job, 'd' dispatch) into compute runs: the segments between render jobs that hold
    at least one compute job."""
    runs, cur = [], []
    for item in timeline:
        if item[1] == 'r':
            if any(k == 'c' for _, k, _ in cur):
                runs.append(cur)
            cur = []
        else:
            cur.append(item)
    if any(k == 'c' for _, k, _ in cur):
        runs.append(cur)
    return runs


def _umd_jobs(events, pid):
    return sorted((f for _, name, _, f in events if name == schema.JOB_DONE_EVENT and
                   f['ProcessId'] == pid and f['JobInfo'] & schema.JOB_INFO_UMD_BATCH),
                  key=lambda f: (f['Qpc[%d]' % PHASE['Submit']], f['Fence']))


def _timelines(marks, frames, items):
    """Per frame index: the items whose QPC lies in [marks[i], marks[i+1])."""
    keys = [q for q, _, _ in items]
    return {i: items[bisect.bisect_left(keys, marks[i]):bisect.bisect_left(keys, marks[i + 1])]
            for i in frames}


def parse_groups(text):
    """'C0=134,C2=44' -> [('C0', 134), ('C2', 44)]."""
    out = []
    for part in text.split(','):
        name, _, count = part.partition('=')
        if not name or not count.isdigit() or not int(count):
            raise DumpError('bad --groups entry %r (want NAME=COUNT)' % part)
        out.append((name, int(count)))
    return out


def _assign_groups(run_counts, groups):
    """Merge consecutive dispatch-holding runs into the named groups by dispatch count.
    Returns {run: group name} or raises DumpError when the counts do not tile."""
    out, it = {}, iter([(r, n) for r, n in enumerate(run_counts) if n])
    for name, want in groups:
        got = 0
        while got < want:
            item = next(it, None)
            if item is None:
                raise DumpError('runs end before group %s is full (%d of %d)' % (name, got, want))
            out[item[0]] = name
            got += item[1]
        if got != want:
            raise DumpError('group %s: runs give %d dispatches, not %d' % (name, got, want))
    if next(it, None) is not None:
        raise DumpError('dispatch runs left after the last group')
    return out


def unsplit_runs(events, window=(14, 84), skip=0.3, anchor='gap'):
    """Calibration source: per compute run, the mean firmware compute ms per frame of an
    unsplit run (no Dispatch events needed; runs are cut at render jobs)."""
    pid, marks, hz = _target(events)
    _check_complete(events, pid, marks)
    frames = _window_frames(marks, hz, window, skip, anchor)
    jobs = _umd_jobs(events, pid)
    items = [(f['Qpc[%d]' % PHASE['Submit']], 'c' if f['JobInfo'] & schema.JOB_INFO_COMPUTE else 'r', f)
             for f in jobs]
    sums, untimed = {}, 0
    for i, tl in _timelines(marks, frames, items).items():
        runs = _frame_runs(tl)
        ms = [[_block_ms(f) for _, k, f in run if k == 'c'] for run in runs]
        if any(v is None for run in ms for v in run):
            untimed += 1
            continue
        sums.setdefault(len(runs), []).append([sum(run) for run in ms])
    if not sums:
        raise DumpError('no timed frames in the calibration window')
    nruns = max(sums, key=lambda n: (len(sums[n]), n))
    keep = sums[nruns]
    return dict(pid=pid, frames_in_window=len(frames), frames=len(keep), untimed_frames=untimed, anchor=anchor,
                anchor_s=((_anchor(marks, hz) if anchor == 'gap' else marks[0]) - marks[0]) / hz,
                other_run_counts={n: len(v) for n, v in sums.items() if n != nruns},
                run_ms=[statistics.mean(f[r] for f in keep) for r in range(nruns)])


def group_table(events, calibration=None, groups=None, window=(14, 84), skip=0.3, anchor='gap'):
    """The per-dispatch table in line 2's EXP3161 Table B key: (group, position in
    group, shader, kind, grid, threads), means over the modal frames of the window,
    and the proportional calibration own x (unsplit run ms / split run ms) per compute
    run (the split run ms counts compute jobs no dispatch owns, as the encoder total
    does on Apple)."""
    pid, marks, hz = _target(events)
    _check_complete(events, pid, marks)
    frames = _window_frames(marks, hz, window, skip, anchor)
    ds = sorted((f for _, name, p, f in events if name == schema.DISPATCH_EVENT and p == pid),
                key=lambda f: (f['Qpc'], f['Sequence']))
    if not ds:
        raise DumpError('no Dispatch events (keyword 0x2 not enabled?)')
    joined = None
    if any(name == schema.SUBMIT_EVENT and p == pid for _, name, p, _ in events):
        # E4: jobs at their UMD call QPC (the order the replay made them) and each
        # dispatch's own job by the Submit join; a window job outside it fails closed
        joined, umd_qpc, _ = submit_join(events, pid)
        lo, hi = marks[min(frames)], marks[max(frames) + 1]
        jobs, items = _umd_jobs(events, pid), []
        for f in jobs:
            q = umd_qpc.get(f['Fence'])
            if q is None:
                if lo <= f['Qpc[%d]' % PHASE['Submit']] < hi:
                    _fail('window_job_not_joined', fence=f['Fence'])
                continue
            items.append((q, 'c' if f['JobInfo'] & schema.JOB_INFO_COMPUTE else 'r', f))
        items += [(f['Qpc'], 'd', f) for f in ds]
    else:
        items = [(f['Qpc[%d]' % PHASE['Submit']], 'c' if f['JobInfo'] & schema.JOB_INFO_COMPUTE else 'r', f)
                 for f in _umd_jobs(events, pid)] + [(f['Qpc'], 'd', f) for f in ds]
    items.sort(key=lambda x: (x[0], x[1] != 'd'))  # a dispatch event precedes its own job
    per_sig, skipped = {}, dict(not_split=0, untimed=0)
    for i, tl in _timelines(marks, frames, items).items():
        runs = _frame_runs(tl)
        rec, ok, why = [], True, 'untimed'
        for r, run in enumerate(runs):
            extra = 0.0
            for k, (q, kind, f) in enumerate(run):
                if kind == 'd':
                    nxt = next((x for x in run[k + 1:] if x[1] == 'd'), None)
                    if joined is not None:
                        own = joined.get(f['Sequence'])
                        mine = [own] if own is not None else []
                    else:
                        mine = [x[2] for x in run[k + 1:] if x[1] == 'c' and (nxt is None or x[0] < nxt[0])]
                    if f['Split'] & schema.SPLIT_MODE != schema.SPLIT_ALL:
                        ok, why = False, 'not_split'
                        break
                    ms = _block_ms(mine[0]) if len(mine) == 1 else None
                    if ms is None:
                        ok = False
                        break
                    rec.append((r, f, ms))
            if not ok:
                break
            if joined is not None:  # every compute job of the run that no dispatch owns
                owned = {joined[x[2]['Sequence']]['Fence'] for x in run
                         if x[1] == 'd' and x[2]['Sequence'] in joined}
                unowned = [x for x in run if x[1] == 'c' and x[2]['Fence'] not in owned]
            else:
                first = next((k for k, x in enumerate(run) if x[1] == 'd'), len(run))
                unowned = run[:first]
            for _, kind, f in unowned:
                ms = _block_ms(f)
                if ms is None:
                    ok = False
                    break
                extra += ms
            rec.append((r, None, extra))
        if not ok:
            skipped[why] += 1
            continue
        sig = (len(runs),) + tuple((r, f['ShaderHash'], f['Indirect'], f['GroupsX'], f['GroupsY'], f['GroupsZ'])
                                   for r, f, _ in rec if f is not None)
        per_sig.setdefault(sig, []).append(rec)
    if not per_sig:
        raise DumpError('no fully timed split frames in the window')
    sig = max(per_sig, key=lambda s: (len(per_sig[s]), s))
    keep = per_sig[sig]
    nruns = sig[0]
    base = [x for x in keep[0] if x[1] is not None]
    n = len(keep)
    own = [statistics.mean(fr[k][2] for fr in ([x for x in rec if x[1] is not None] for rec in keep))
           for k in range(len(base))]
    extra = [statistics.mean(sum(x[2] for x in rec if x[1] is None and x[0] == r) for rec in keep)
             for r in range(nruns)]
    split_ms = [extra[r] + sum(own[k] for k, x in enumerate(base) if x[0] == r) for r in range(nruns)]
    counts = [sum(1 for x in base if x[0] == r) for r in range(nruns)]
    summary = dict(pid=pid, frames_in_window=len(frames), frames=n, skipped_frames=skipped, anchor=anchor,
                   anchor_s=((_anchor(marks, hz) if anchor == 'gap' else marks[0]) - marks[0]) / hz,
                   other_signatures=sum(len(v) for s, v in per_sig.items() if s != sig),
                   window_s=list(window) if window else None, runs=nruns, run_dispatches=counts,
                   run_split_ms=split_ms, run_extra_ms=extra)
    scale = [None] * nruns
    cal_ms = None
    if calibration is not None:
        if len(calibration['run_ms']) != nruns:
            raise DumpError('calibration run has %d compute runs, the split run %d' % (
                len(calibration['run_ms']), nruns))
        # The frame is a cycle of runs and the unsplit run (no E4 Submit events) cuts it
        # by the KMD Submit stamp, which lags the UMD present: EXP3180 run B started
        # its frames one run later than run C. Take the one cyclic rotation under which
        # every unsplit run is within CAL_RATIO of its split run; none or several: refuse.
        rots = [r for r in range(nruns) if all(
            split_ms[k] and 1 / CAL_RATIO <= calibration['run_ms'][(k + r) % nruns] / split_ms[k] <= CAL_RATIO
            for k in range(nruns))]
        if len(rots) != 1:
            raise DumpError('calibration runs match the split runs under %d rotations (want 1)' % len(rots))
        cal_ms = [calibration['run_ms'][(k + rots[0]) % nruns] for k in range(nruns)]
        scale = [cal_ms[r] / split_ms[r] for r in range(nruns)]
        summary.update(calibration=calibration, calibration_rotation=rots[0], run_scale=scale)
    names = _assign_groups(counts, groups) if groups else {}
    rows, gpos = [], {}
    for k, (r, f, _) in enumerate(base):
        g = names.get(r, '')
        gpos[g] = gpos.get(g, -1) + 1
        rows.append(dict(group=g, group_position=gpos[g] if g else '', run=r,
                         shader_hash='%016x' % f['ShaderHash'], kind='i' if f['Indirect'] else 'd',
                         groups='%dx%dx%d' % (f['GroupsX'], f['GroupsY'], f['GroupsZ']),
                         threads='%dx%dx%d' % (f['ThreadsX'], f['ThreadsY'], f['ThreadsZ']),
                         frames=n, own_ms='%.5f' % own[k],
                         cal_prop_ms='%.5f' % (own[k] * scale[r]) if scale[r] is not None else '',
                         run_scale='%.5f' % scale[r] if scale[r] is not None else ''))
    if groups:
        summary['groups'] = {name: dict(
            dispatches=sum(1 for x in rows if x['group'] == name),
            own_ms=sum(float(x['own_ms']) for x in rows if x['group'] == name),
            cal_prop_ms=sum(float(x['cal_prop_ms']) for x in rows if x['group'] == name and x['cal_prop_ms']),
            unsplit_ms=sum(cal_ms[r] for r, v in names.items() if v == name)
            if calibration else None) for name, _ in groups}
    return rows, summary


GROUP_TABLE_COLUMNS = ['group', 'group_position', 'run', 'shader_hash', 'kind', 'groups', 'threads',
                       'frames', 'own_ms', 'cal_prop_ms', 'run_scale']


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('dump')
    parser.add_argument('--skip', type=float, default=0.3)
    parser.add_argument('--csv')
    parser.add_argument('--compare', help='a UMD measurement log of the same run (K1)')
    parser.add_argument('--compare-971', help='a v5 Wom1JobTiming971(Hot) snapshot of the same boot (K1)')
    parser.add_argument('--dispatches', help='T8: write the per-dispatch CSV here (keyword 0x2 run)')
    parser.add_argument('--group-table', help='write the EXP3161-keyed per-dispatch table here '
                        '(split-arm run, keyword 0x3)')
    parser.add_argument('--calibrate', help='the unsplit run (dump) of the same boot for --group-table')
    parser.add_argument('--groups', help='group names and dispatch counts, e.g. C0=134,C2=44,C4=1,C6=6')
    parser.add_argument('--window', nargs=2, type=float, metavar=('LO', 'HI'), default=[14.0, 84.0],
                        help='--group-table window, s after the anchor (default 14 84)')
    parser.add_argument('--anchor', choices=('gap', 'first'), default='gap',
                        help="--group-table window anchor: agx_gm_perf.py's (default) or the first present")
    parser.add_argument('--join-check', action='store_true',
                        help='E4: prove the Submit join of the target process (JOIN_OK / JOIN_FAIL_CLOSED)')
    args = parser.parse_args()
    try:
        with open_dump(args.dump) as handle:
            events = read_dump(handle)
    except DumpError as error:
        print('agx_etw_frame_budget: %s' % error, file=sys.stderr)
        return 2
    try:
        return _main(args, events)
    except JoinFailClosed as error:
        print('JOIN_FAIL_CLOSED %s' % error)
        return 3


def _main(args, events):
    if args.join_check:
        pid = _target(events)[0]
        joined, _, report = submit_join(events, pid)
        print(json.dumps(report, indent=1))
        print('JOIN_OK pid=%d joined=%d' % (pid, len(joined)))
        return 0
    if args.group_table:
        try:
            calibration = None
            if args.calibrate:
                with open_dump(args.calibrate) as handle:
                    calibration = unsplit_runs(read_dump(handle), tuple(args.window), anchor=args.anchor)
            groups = parse_groups(args.groups) if args.groups else None
            rows, summary = group_table(events, calibration, groups, tuple(args.window), anchor=args.anchor)
        except DumpError as error:
            print('agx_etw_frame_budget: %s' % error, file=sys.stderr)
            return 2
        with open(args.group_table, 'w', newline='') as out:
            writer = csv.DictWriter(out, fieldnames=GROUP_TABLE_COLUMNS)
            writer.writeheader()
            writer.writerows(rows)
        print(json.dumps(summary, indent=1))
        return 0
    if args.dispatches:
        try:
            rows, summary = dispatch_table(events, args.skip)
        except DumpError as error:
            print('agx_etw_frame_budget: %s' % error, file=sys.stderr)
            return 2
        with open(args.dispatches, 'w', newline='') as out:
            writer = csv.DictWriter(out, fieldnames=['frame', 'position', 'sequence', 'shader_hash',
                                                     'groups', 'threads', 'indirect', 'split',
                                                     'fence', 'gpu_ms', 'qpc'], extrasaction='ignore')
            writer.writeheader()
            writer.writerows(rows)
        print(json.dumps(summary, indent=1))
        return 0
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
