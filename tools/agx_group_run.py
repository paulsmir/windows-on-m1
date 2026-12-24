#!/usr/bin/env python3
"""Do two binaries of one compute shader write the same? Runs one workgroup of 128 lanes of both on the host, on invented
memory, for many seeds (tools/agx_group_run.c), and compares every device load address and
every device write of every lane, in order, and the memory left.

Usage: agx_group_run.py A.agxr B.agxr SHARED_BYTES [--seeds=N] [--uniform=HALF:VALUE ...]
                          [--memory=BUFFER:STRIDE:FIRST:LAST:KIND ...] [--steps] [--hits]

BUFFER is the number of the 32-bit uniform pair that holds its address (u6_u7: 6); KIND see agx_group_run.c, invented().

Executed are the instructions as the applegpu disassembler decodes them from the final bytes, exec mask (r0l) included,
32 lanes per simdgroup, simdgroups in turn between barriers. Undefined registers and groupshared bytes that were never
stored are tracked; one that reaches a store, an address, a condition or an atomic stops the run.
The result of a device load, a texture sample or a device atomic is undefined until the next wait, and a register is undefined
behind an instruction that marks it as read for the last time (.discard), unless the instruction writes it.
Not modelled: time, which of the two wait slots is meant, rounding details (one rounding from double, the same
for both), the preamble (its uniforms are arguments). 8- and 16-bit groupshared loads zero-extend, stores take the low bits. The sum of address and index does not wrap.
An instruction or operand form that is not known ends the run with an error.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
NAME = {'wait': 'wait', 'trap': 'wait', 'stop': 'stop', 'threadgroup_barrier': 'barrier', 'jmp_exec_none': 'jnone',
        'jmp_exec_any': 'jany', 'pop_exec': 'pop', 'if_icmp': 'ificmp', 'push_exec': 'ificmp', 'if_fcmp': 'iffcmp', 'while_icmp': 'whicmp',
        'while_fcmp': 'whfcmp', 'else_fcmp': 'elsex', 'threadgroup_load': 'sload', 'threadgroup_store': 'sstore',
        'device_load': 'dload', 'device_store': 'dstore', 'atomic': 'atomic', 'get_sr': 'sr', 'mov_imm': 'movi',
        'iadd': 'iadd', 'isub': 'isub', 'imadd': 'imadd', 'bfi': 'bfi', 'bfeil': 'bfeil', 'mov': 'mov', 'and': 'and',
        'or': 'or', 'bitop': 'andn', 'popcount': 'popcount', 'ffs': 'ffs', 'icmpsel': 'icmpsel', 'fcmpsel': 'fcmpsel',
        'fadd32': 'fadd', 'fmul32': 'fmul', 'fmadd32': 'fmadd', 'rcp': 'rcp', 'rsqrt': 'rsqrt', 'rsqrt_special': 'rsqrts',
        'icmp_ballot': 'ballot', 'simd_shuffle': 'shuffle', 'simd_prefix_iadd': 'prefix', 'xor': 'xor', 'log2': 'log2', 'ceil': 'ceil', 'fadd16': 'fadd',
        'texture_sample': 'sample', 'update_exec': 'wait'}
HALF = {'log2', 'ceil', 'fadd16'}   # half float sources and results are modelled for these
FLOAT = {'if_fcmp', 'while_fcmp', 'fcmpsel', 'fadd32', 'fmul32', 'fmadd32', 'rcp', 'rsqrt', 'rsqrt_special'} | HALF
SATURATE = {'fadd32', 'fmul32', 'fmadd32'}
NONE = '- 0 0 0 0 0 0'


def operand(name, is_float, half=False):
    m = re.fullmatch(r'([ru])(\d+)([lh]?)((?:\.(?:sx|neg|abs|cache|discard))*)', name)
    if m:
        if is_float and m[3] and not half:
            raise SystemExit('GROUP_RUN half float ' + name)
        return '%s %d %d %d %d %d 0' % (m[1], 2 * int(m[2]) + (m[3] == 'h'), 1 if m[3] else 2, '.sx' in m[4],
                                       '.neg' in m[4], '.abs' in m[4])
    if is_float:
        import struct
        return 'i 0 2 0 0 0 %d' % struct.unpack('<I', struct.pack('<f', float(name)))
    return 'i 0 2 0 0 0 %d' % (int(name, 0) & 0xffffffff)


def line(ins, index, free):
    """one row of the table: off op cc width count lsl target n free, six operands"""
    name, _, sat = ins.text.split()[0].partition('.')
    op = [x.strip() for x in ins.text.partition(' ')[2].split(',') if x.strip()]
    if name not in NAME or sat not in ('', 'sat') or (sat and name not in SATURATE):
        raise SystemExit('GROUP_RUN unknown instruction ' + ins.text)
    f, cc, width, count, n = name in FLOAT, '-', 0, 0, int(bool(sat))
    lsl = next((int(x[4:]) for x in op if x.startswith('lsl')), 0)
    op = [x for x in op if not x.startswith('lsl')]
    form = lambda ok: ok or sys.exit('GROUP_RUN form not known: ' + ins.text)
    target = index[ins.target] if ins.target is not None else 0
    short = lambda c: c.replace('nueq', 'neq').replace('ueq', 'eq').replace('ult', 'lt').replace('ugt', 'gt')
    if name == 'update_exec':      # the mask is read from r0l before every instruction
        form(op == ['r0l'])
        o = []
    elif name in ('wait', 'trap', 'stop', 'threadgroup_barrier') or name.startswith('jmp'):
        o = []
    elif name == 'push_exec':     # an if that every lane takes
        cc, n, o = 'eq', int(op[1]), ['0', '0']
    elif name == 'pop_exec':
        n, o = int(op[1]), []
    elif name == 'else_fcmp':
        form(op[1:] == ['eq', '0.0', '0.0', '1'])
        o = []
    elif name.startswith(('if', 'while')):
        cc, n, o = short(op[1]), int(op[4]), op[2:4]
    elif name.startswith('threadgroup'):
        width, count = {'i8': 1, 'i16': 2, 'i32': 4}[op[0]], len(op[1])
        # the index counts elements of the format times the step (bits 40-42); without a step only 0 is known
        step = ins.bytes[5] & 7
        form((op[4] == '0' or step in (1, 2, 4)) and re.fullmatch(r'-?\d+', op[4]) and 'xyzw'.startswith(op[1]))
        lsl = int(op[4]) * width * step
        o = [op[2].split('_')[0], op[3]]
    elif name.startswith('device'):
        form(op[1] == 'i32' and 'xyzw'.startswith(op[2]) and op[6] == 'unsigned')
        count, o = len(op[2]), [op[3].split('_')[0], op[4].split('_')[0], op[5]]
    elif name == 'texture_sample':
        form(op[3:6] == ['none', 'x', '0b00'] and op[7] == 'None' and op[10] == 'tex_2d' and op[12] == 'lod_min')
        o = [op[6], re.fullmatch(r'ts(\d+)', op[8])[1], *op[11].split('_'), op[13]]
    elif name == 'atomic':
        cc = op[0]
        form(cc in ('add', 'or'))
        o = [op[2], op[3].split('_')[0], op[4], op[6]]
    elif name == 'get_sr':
        number = re.match(r'sr(\d+)', op[1])[1]
        form(number in ('0', '48', '52', '58', '59', '80'))  # 48, 80: groups of one dimension only
        o = [op[0], number]
    elif name == 'mov_imm':
        o = op[:2]
    elif name == 'bitop':
        form(op[0] == '0100')
        o = op[1:]
    elif name in ('icmpsel', 'fcmpsel', 'icmp_ballot'):
        if name == 'icmp_ballot':
            op[:2] = op[1::-1]
        cc, o = short(op[0]), op[1:]
    else:
        mask = -1
        if name == 'bfeil' and len(op) == 5 and op[4].startswith('mask '):
            mask = int(op.pop()[5:], 0)     # the bits that are kept
        form(name not in ('bfi', 'bfeil') or (op[1] == '0' and len(op) == 4))
        lsl, o = mask if name == 'bfeil' else lsl, op
    form(len(o) <= 6)
    value = [NONE if x == 'None' else operand(x, f and (name.startswith(('if', 'while')) or 0 < k < (3 if name == 'fcmpsel' else 9)), name in HALF)
             for k, x in enumerate(o)]
    value = [v + (' 1' if '.discard' in x else ' 0') for v, x in zip(value, o)]
    return ' '.join(map(str, [ins.off, NAME[name], cc, width, int(name == 'wait') or count, lsl, target, n, int(free)] + value +
                        [NONE + ' 0'] * (6 - len(o))))


def decode(data):
    from agx_rewrite import parse
    from agx_tg_narrow import Blob
    blob = Blob(data)
    return blob, parse(blob.main)


def table(data, shared, uniforms, rules, free=()):
    blob, ins = decode(data)
    u = [0] * 512
    for h in range(blob.const_base, blob.const_base + blob.const_count):
        u[h] = blob.const(h)
    for h, v in uniforms.items():
        if u[h] or blob.const_base <= h < blob.const_base + blob.const_count:
            raise SystemExit('GROUP_RUN uniform %d belongs to the file' % h)
        u[h] = v
    index = {i.off: n for n, i in enumerate(ins)}
    return 'shared %d rules %d\n%s\n%s\n%s\n' % (shared, len(rules), '\n'.join(rules), ' '.join(map(str, u)), '\n'.join(line(i, index, i.off in free) for i in ins))


def build(out, simdgroups=4):
    binary = Path(out) / f'agx_group_run{simdgroups}'
    subprocess.run(['clang', '-O2', '-std=c11', '-Wall', '-Werror', f'-DSIMDGROUPS={simdgroups}', '-o', str(binary), str(HERE / 'agx_group_run.c'), '-lm'],
                   check=True)
    return binary


def compare(binary, a, b, shared, uniforms, rules, seeds=1000, first=0, hits=False, steps=False):
    """{seeds, stops, wrong, writing, writes}, the first reason, {offset: lanes} of B

    steps: both have the same instructions at the same places, up to widths and addresses of groupshared accesses; then every
    lane must also take the same path and leave the same in every register, except for the results of the instructions
    that differ or read a constant that does. The results of differing selects are compared: they are what the loaded flags are for."""
    free = set()
    if steps:
        (f, x), (g, y) = decode(a), decode(b)
        moved = {h for h in range(f.const_base, f.const_base + f.const_count) if f.const(h) != g.const(h)}
        reads = lambda i: {2 * int(n) + (l == 'h') + k for n, l in re.findall(r'\bu(\d+)([lh]?)', i.text) for k in range(1 if l else 2)}
        if [(i.off, i.text.split()[0], i.target) for i in x] != [(i.off, i.text.split()[0], i.target) for i in y]:
            raise SystemExit('GROUP_RUN the two files differ in more than operands')
        free = {i.off for i, j in zip(x, y) if (i.bytes != j.bytes or moved & reads(i)) and not i.text.startswith('icmpsel')}
    with tempfile.TemporaryDirectory(prefix='agx-group-run-') as d:
        for name, data in (('a', a), ('b', b)):
            (Path(d) / name).write_text(table(data, shared, uniforms, rules, free))
        run = subprocess.run([str(binary), d + '/a', d + '/b', str(first), str(seeds), str(int(steps))] + ['hits'] * hits,
                             capture_output=True, text=True, check=True, timeout=600)
    rows = [l.split() for l in run.stdout.splitlines()]
    last = next(r for r in rows if r[0] == 'RUN')
    return (dict(zip(last[1::2], map(int, last[2::2]))),
            next((' '.join(r) for r in rows if r[0] in ('STOP', 'DIFFER')), ''),
            {int(r[1], 16): int(r[2]) for r in rows if r[0] == 'HIT'})


def main(argv):
    files = [a for a in argv if not a.startswith('--')]
    opt = [a[2:].split('=', 1) for a in argv if a.startswith('--')]
    if len(files) != 3:
        raise SystemExit(__doc__)
    uniforms = {int(v.split(':')[0]): int(v.split(':')[1], 0) for k, *v in opt if k == 'uniform' for v in v}
    seeds = next((int(v[0]) for k, *v in opt if k == 'seeds'), 1000)
    with tempfile.TemporaryDirectory(prefix='agx-group-run-') as d:
        result, first, hits = compare(build(d), Path(files[0]).read_bytes(), Path(files[1]).read_bytes(), int(files[2]),
                                      uniforms, [v[0].replace(':', ' ') for k, *v in opt if k == 'memory'],
                                      seeds, hits=['hits'] in opt, steps=['steps'] in opt)
    print('GROUP_RUN', 'SAME' if not result['wrong'] and not result['stops'] else 'NOT_SAME', result, first)
    for off, n in hits.items():
        print('%x %d' % (off, n))
    return 0 if not result['wrong'] and not result['stops'] else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
