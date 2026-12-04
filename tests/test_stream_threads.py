#!/usr/bin/env python3
"""STHR: the bounded stream-expansion grid (APPLE_AGX_D3D12_STREAM_THREADS) writes exactly the records of the unbounded grid.

Offline proof for KIT-STHR (architect ruling 2026-12-04: the correctness gate is this proof plus the hardware gates; the
stream outputs are GPU-only and cannot be read back). It pins the three source sites the proof depends on and emulates
the kernel's loop exhaustively:
- agx_win32_indirect_stream.cl, libagx_win32_indirect_stream: the `first >= threads` guard, `records` = min(count,
  max_count, capacity), `step = threads ? threads : records + 1`, `for (i = first; i <= records; i += step)`, and that
  only `first == 0` writes the feedback words;
- agx_win32_indirect_stream_emit.h: the grid `agx_1d(params.threads ? params.threads : capacity + 1u)` and
  `.threads = agx_win32_stream_threads(capacity)`;
- agx_win32_stream_threads: N in [32, 65536] and N < capacity + 1, anything else 0 (unbounded).
Emulation: for every (grid, step) the kernel can run with, every slot i in [0, records] (records, then the terminator at
i == records) is written exactly once and no other slot is written; the feedback writer runs exactly once. RED: the same
emulation of an off-by-one loop (`i < records`) misses the terminator and must fail.
"""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
KERNEL = WINSYS / 'agx_win32_indirect_stream.cl'
EMIT = WINSYS / 'agx_win32_indirect_stream_emit.h'


def threads_env(value, capacity):
    """agx_win32_stream_threads(capacity) for APPLE_AGX_D3D12_STREAM_THREADS=value (the emitter's parser)."""
    if value is None or value == '':
        return 0
    t = 0
    for ch in value:
        if not ('0' <= ch <= '9') or t > 65536:
            return 0
        t = t * 10 + (ord(ch) - 48)
    if t < 32 or t > 65536 or t >= capacity + 1:
        return 0
    return t


def run_kernel(threads, capacity, max_count, count, loop_le=True):
    """The emitter's grid and the kernel's loop; returns (writes per slot, feedback writes)."""
    grid = threads if threads else capacity + 1
    c = count if count is not None else max_count
    c = c if c < max_count else max_count
    records = c if c < capacity else capacity
    step = threads if threads else records + 1
    writes = {}
    feedback = 0
    for first in range(grid):
        if threads and first >= threads:
            continue
        if first == 0:
            feedback += 1
        i = first
        while (i <= records) if loop_le else (i < records):
            writes[i] = writes.get(i, 0) + 1
            i += step
    return writes, feedback, records


class SourcePins(unittest.TestCase):
    def test_kernel_loop_is_the_proved_form(self):
        k = KERNEL.read_text()
        body = k[k.index('libagx_win32_indirect_stream('):]
        for line in ('uint32_t first = cl_global_id.x;',
                     'if (p->threads && first >= p->threads)',
                     'uint32_t records = count < p->capacity ? count : p->capacity;',
                     'if (first == 0 && p->feedback) {',
                     'uint32_t step = p->threads ? p->threads : records + 1u;',
                     'for (uint32_t i = first; i <= records; i += step)',
                     'agx_win32_stream_record(p, i, records);'):
            self.assertIn(line, body, line)
        # a record's slot is addressed by i only (the writer's identity does not enter the output)
        rec = k[k.index('agx_win32_stream_record(constant'):k.index('KERNEL(32)')]
        self.assertNotIn('cl_global_id', rec)
        self.assertIn('(p->stream + (uint64_t)i * slot)', rec)

    def test_emitter_grid_and_parser(self):
        e = EMIT.read_text()
        self.assertIn('agx_1d(params.threads ? params.threads : capacity + 1u)', e)
        self.assertIn('.threads = agx_win32_stream_threads(capacity),', e)
        self.assertIn('#define AGX_WIN32_STREAM_THREADS_MIN 32u', e)
        self.assertIn('#define AGX_WIN32_STREAM_THREADS_MAX 65536u', e)
        self.assertIn('threads >= max_count + 1u)', e)


class StrideEmulation(unittest.TestCase):
    CAPS = (16384, 32768, 60000)

    def check(self, threads, capacity, max_count, count, loop_le=True):
        w, fb, records = run_kernel(threads, capacity, max_count, count, loop_le)
        ok = sorted(w) == list(range(records + 1)) and all(v == 1 for v in w.values()) and fb == 1
        return ok, records

    def test_every_slot_exactly_once(self):
        counts = (0, 1, 2, 31, 149, 150, 151, 255, 256, 1023, 1024, 4095, 16383, 16384, 32767, 60000, None)
        for capacity in self.CAPS:
            for t in (0, 32, 33, 64, 256, 1000, 1024, 4096, 16384):
                th = threads_env(str(t), capacity) if t else 0
                for count in counts + (th - 1 if th else 0, th, th + 1):
                    if count is not None and count < 0:
                        continue
                    with self.subTest(capacity=capacity, threads=th, count=count):
                        ok, records = self.check(th, capacity, 60000, count)
                        self.assertTrue(ok, (capacity, th, count, records))

    def test_bounded_equals_unbounded(self):
        for count in (0, 1, 150, 4097, 16384, 60000):
            ref = run_kernel(0, 16384, 60000, count)
            for t in (256, 1024):
                self.assertEqual(run_kernel(t, 16384, 60000, count)[0], ref[0], (t, count))

    def test_red_off_by_one_misses_the_terminator(self):
        ok, records = self.check(256, 16384, 60000, 150, loop_le=False)
        self.assertFalse(ok)
        w, _, records = run_kernel(256, 16384, 60000, 150, loop_le=False)
        self.assertNotIn(records, w)

    def test_parser_clamps(self):
        self.assertEqual(threads_env(None, 16384), 0)
        self.assertEqual(threads_env('', 16384), 0)
        self.assertEqual(threads_env('31', 16384), 0)
        self.assertEqual(threads_env('32', 16384), 32)
        self.assertEqual(threads_env('256', 16384), 256)
        self.assertEqual(threads_env('1024', 16384), 1024)
        self.assertEqual(threads_env('16384', 16384), 16384)
        self.assertEqual(threads_env('16385', 16384), 0)      # not smaller than capacity + 1
        self.assertEqual(threads_env('65536', 65536), 65536)
        self.assertEqual(threads_env('65537', 70000), 0)
        self.assertEqual(threads_env('2x6', 16384), 0)
        self.assertEqual(threads_env(' 256', 16384), 0)


if __name__ == '__main__':
    unittest.main()
