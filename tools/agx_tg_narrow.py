#!/usr/bin/env python3
"""Measurement variants of one of our own compiled kernels: groupshared 0/1 words loaded and stored as 16 or 8 bits.

Usage: agx_tg_narrow.py IN.agxr OUT.agxr 16|8 LOW:HIGH[,LOW:HIGH...]
LOW:HIGH are byte ranges of groupshared memory that hold only triples of 0/1 words, 12 bytes per triple.

It answers one question: what does a byte of threadgroup traffic cost? So nothing but the access width changes:
  load   i32 xyz -> i16 / i8 xyz of the same address, the result in three half registers of the same registers;
  select the three compares with 0 read these half registers instead of the words;
  store  i32 x -> i16 / i8 x of the low half of the same register;
  address of the second and third word of a triple: +2 / +4 or +1 / +2 instead of +4 / +8 (an immediate of the iadd or a
         constant of the file), so that one load still covers the triple. Triples keep their 12-byte distance.
Same instructions in the same order and of the same length, same registers, waits, branches and groupshared size.
Narrow loads zero-extend into the half register: Mesa relies on it (agx_compile.c, u2u16 / u2u32 of an 8-bit value is a
mov; only a truncation masks).
Anything that does not match this form is refused; the tool is no compiler pass. AGXR version 2 files only.
"""
import re
import struct
import sys

FORMAT = {8: 0, 16: 1, 32: 2}


class Refused(Exception):
    pass


def need(ok, *why):
    if not ok:
        raise Refused(' '.join(map(str, why)))


class Blob:
    def __init__(self, data):
        self.data = bytearray(data)
        w = struct.unpack('<4s15I', data[:64])
        need(w[0] == b'AGXR' and w[1] == 2, 'not a version 2 file')
        self.main_at, self.main_size = 64 + w[3], w[8]
        self.const_base, self.const_at, self.const_count = w[11], 64 + w[12], w[13]

    @property
    def main(self):
        return bytes(self.data[self.main_at:self.main_at + self.main_size])

    def const(self, half):
        i = half - self.const_base
        return struct.unpack_from('<H', self.data, self.const_at + 2 * i)[0] if 0 <= i < self.const_count else None

    def set_const(self, half, value):
        need(self.const(half) is not None, 'uniform half', half, 'is not a constant of the file')
        struct.pack_into('<H', self.data, self.const_at + 2 * (half - self.const_base), value)


def halves(name):
    """Register or uniform operand -> (file, first half, halves), None for anything else"""
    m = re.match(r'([ru])(\d+)([lh]?)(\.|$)', name)
    return m and (m[1], 2 * int(m[2]) + (m[3] == 'h'), 1 if m[3] else 2)


def span(name):
    """half registers of a register operand"""
    r = halves(name)
    return list(range(r[1], r[1] + r[2])) if r and r[0] == 'r' else []


def operands(ins):
    return [x.strip() for x in ins.text.partition(' ')[2].split(',') if x.strip()]


def narrow(data, bits, ranges):
    """(new file, counts)"""
    from agx_rewrite import parse, set_raw_fields
    need(bits in (8, 16), 'bits')
    blob, step = Blob(data), bits // 8
    ins = parse(blob.main)
    out = [i.bytes for i in ins]
    inside = lambda a: any(lo <= a < hi for lo, hi in ranges)
    triple = lambda a: next((a - lo) % 12 for lo, hi in ranges if lo <= a < hi)
    count = dict(loads=0, selects=0, stores=0, immediates=0, constants=0)
    moved = {}          # uniform half -> new constant
    movers = set()      # the iadds that read them
    targets = {i.target for i in ins if i.target is not None}

    def writer(k, half):
        """the last instruction before k that writes the half register, in the same straight piece of code"""
        for j in range(k - 1, -1, -1):
            need(ins[j + 1].off not in targets, 'a jump lands between an address and its store', hex(ins[k].off))
            need(ins[j].target is None and not re.match('(if|else|while|pop|push)', ins[j].text), 'control flow before',
                 hex(ins[k].off))
            if half in reads_writes(ins[j])[1]:
                return j
        raise Refused('no writer')

    def loaded(i):
        return [h for x in next(o for o in operands(i) if re.match(r'r\d+[lh]?(_|$)', o)).split('_') for h in span(x)]

    def reads_writes(i):
        """half registers read and written; a name that is no register is ignored"""
        op, name = operands(i), i.text.split()[0]
        if name.endswith('_store') or name == 'atomic':
            return [h for o in op for x in o.split('_') for h in span(x)], []
        if name.endswith('_load'):
            to = loaded(i)
            at = next(n for n, o in enumerate(op) if re.match(r'r\d+[lh]?(_|$)', o))
            return [h for o in op[at + 1:] for x in o.split('_') for h in span(x)], to
        if re.match('(if|else|while|pop|push|jmp)', name):
            return [h for o in op[1:] for h in span(o)], []
        d = 1 if name in ('icmpsel', 'fcmpsel', 'bitop') else 0
        return [h for n, o in enumerate(op) if n != d for h in span(o)], span(op[d]) if op else []

    def readers(k, first):
        """[(component, instruction)]: the one compare with 0 of each of the three words loaded by k. Refused when any
        other instruction may see one of the six half registers before they are written again."""
        six, wanted, found = set(range(first, first + 6)), {0, 1, 2}, []
        back = [(ins.index(next(x for x in ins if x.off == j.target)), j.idx) for j in ins
                if j.target is not None and j.target <= ins[k].off < j.off]
        need(len(back) == 1, 'not in exactly one loop', hex(ins[k].off))
        nest, left = [], set()      # per open if: the six at its start and at its else; the six of lanes that leave
        for j in list(range(k + 1, len(ins))) + list(range(back[0][0], k)):
            name, op = ins[j].text.split()[0], operands(ins[j])
            if j == back[0][0]:
                six, nest = at_back, []
            r, w = reads_writes(ins[j])
            seen = six & set(r)
            if seen:
                n = (min(seen) - first) // 2
                need(n in wanted and not nest and name == 'icmpsel' and op[0] == 'ueq' and op[3] == '0' and
                     seen == {first + 2 * n, first + 2 * n + 1} == set(span(op[2])) and not seen & set(span(op[4]) + span(op[5])),
                     'other use of a flag loaded at', hex(ins[k].off), ':', hex(ins[j].off), ins[j].text)
                wanted.remove(n)
                found.append((n, j))
            need(not set(w) & {first + n for n in wanted}, 'a flag is overwritten before its use at', hex(ins[j].off))
            six = six - set(w)
            if name.startswith('if'):
                need(op[-1] == '1', 'nesting', ins[j].text)
                nest.append((six, six))
            elif name.startswith('else') and nest:
                nest[-1] = (nest[-1][0], six)
                six = nest[-1][0]
            elif name == 'pop_exec':
                for _ in range(int(op[-1])):
                    six = six | (nest.pop()[1] if nest else left)
            elif name.startswith('while') or 0 in w:        # lanes leave the loop: they come back behind it
                need(int(op[-1] if name.startswith('while') else op[1]) == len(nest) + 1, 'leaves less than the loop', ins[j].text)
                left = left | six
            if j == back[0][1]:
                at_back = six | left
        need(not wanted, 'a flag has no compare', hex(ins[k].off))
        return found

    def is_flag(k, reg):
        """the stored register is 1 or 0 by one select"""
        w = ins[writer(k, halves(reg)[1])]
        return w.text.split()[0] in ('fcmpsel', 'icmpsel') and operands(w)[-2:] == ['1', '0']

    for k, i in enumerate(ins):
        op = operands(i)
        need('threadgroup_atomic' not in i.text, 'threadgroup atomic')
        if not i.text.startswith(('threadgroup_load', 'threadgroup_store')):
            continue
        fmt, mask, reg, base, index = op
        load, size = i.text.startswith('threadgroup_load'), len(mask) * 4
        need(fmt == 'i32' and index == '0', 'form of', i.text)
        b = halves(base)
        if base == '0' or b[0] == 'u':          # a fixed address
            at = 0 if base == '0' else blob.const(b[1])
            need(at is not None, 'unknown address of', i.text)
            hit = [inside(a) for a in range(at, at + size)]
            if not any(hit):
                continue
            need(load and all(hit) and mask == 'xyz' and triple(at) == 0, 'form of', i.text)
            first = halves(reg.split('_')[0])[1]
            out[k] = set_raw_fields(i.bytes, i.desc, {'F': FORMAT[bits], 'Rt': 0})
            count['loads'] += 1
            for n, j in readers(k, first):
                out[j] = set_raw_fields(ins[j].bytes, ins[j].desc, {'A': (first + n) & 63, 'Ax': (first + n) >> 6, 'At': HALF})
                count['selects'] += 1
            continue
        # a computed address: iadd rA, <constant>, <index * 12>
        need(not load, 'load from a computed address', i.text)
        j = writer(k, b[1])
        a = operands(ins[j])
        for x in ins[k + 1:]:       # the address is used once
            rw = reads_writes(x)
            need(b[1] not in rw[0], 'an address is used twice', x.text)
            if b[1] in rw[1] or x.target is not None:
                break
        need(ins[j].text.startswith('iadd') and len(a) == 3, 'address of', i.text, 'from', ins[j].text)
        u = halves(a[1])
        at = blob.const(u[1]) if u and u[0] == 'u' else int(a[1]) if a[1].isdigit() else None
        need(at is not None, 'unknown address of', i.text)
        if not inside(at):
            continue
        part = triple(at)
        need(mask == 'x' and part in (0, 4, 8) and is_flag(k, reg), 'not a flag store:', i.text)
        out[k] = set_raw_fields(i.bytes, i.desc, {'F': FORMAT[bits], 'Rt': 0})
        count['stores'] += 1
        new = at - part + part // 4 * step
        if new != at and u:
            need(moved.get(u[1], new) == new, 'constant moved twice')
            moved[u[1]] = new
            movers.add(j)
            count['constants'] += 1
        elif new != at:
            f = dict(ins[j].desc.decode_raw_fields(int.from_bytes(ins[j].bytes, 'little')))
            need(f['A'] | f['Ax'] << 6 == at, 'immediate form', ins[j].text)
            out[j] = set_raw_fields(ins[j].bytes, ins[j].desc, {'A': new & 63, 'Ax': new >> 6})
            count['immediates'] += 1
    for half, value in moved.items():
        for j, i in enumerate(ins):
            for name in re.split(r'[,_\s]+', i.text.partition(' ')[2]):
                r = halves(name)
                need(not (r and r[0] == 'u' and r[1] <= half < r[1] + r[2] and j not in movers),
                     'constant has another use:', i.text)
        blob.set_const(half, value)
    new = b''.join(out)
    need(len(new) == blob.main_size, 'size')
    blob.data[blob.main_at:blob.main_at + blob.main_size] = new
    again = parse(new)
    need([(x.off, x.mnem, x.target) for x in again] == [(x.off, x.mnem, x.target) for x in ins], 'other instructions')
    return bytes(blob.data), count


HALF = 1                # source type of a plain 16-bit register (checked by check_encoding)


def check_encoding():
    from agx_rewrite import asm, decode_one
    b = decode_one(asm('icmpsel ueq, r6.cache, r9l, 0, r14, r18'), 0)
    f = dict(b.desc.decode_raw_fields(int.from_bytes(b.bytes, 'little')))
    need((f['At'], f['A'] | f['Ax'] << 6) == (HALF, 18), 'encoding of a half register source', f)


def main(argv):
    if len(argv) != 4:
        raise SystemExit(__doc__)
    check_encoding()
    ranges = [tuple(int(x, 0) for x in r.split(':')) for r in argv[3].split(',')]
    with open(argv[0], 'rb') as f:
        data, count = narrow(f.read(), int(argv[2]), ranges)
    with open(argv[1], 'wb') as f:
        f.write(data)
    print('TG_NARROW', argv[1], count)


if __name__ == '__main__':
    main(sys.argv[1:])
