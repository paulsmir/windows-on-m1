"""Computes what a compute shader stores, from the final NIR the translation
fixtures print (--print-final): 32-bit integers, branches but no loops.

The bindings are a model of the driver's: slots and heap ranges come from the
fixture's BINDING lines, every descriptor is an entry of one table, and the
caller says what a descriptor holds. An instruction the model does not know
raises, so a test cannot pass by leaving one out.
"""
import re

M = 0xffffffff
HEAP_TABLE, STRIDE, TEXTURE = 14, 160, 64  # dxbc_bindings.h
CBV, SRV, UAV = 0, 1, 2
OPS = {'iadd': lambda a, b: a + b, 'isub': lambda a, b: a - b, 'imul': lambda a, b: a * b, 'amul': lambda a, b: a * b,
       'iand': lambda a, b: a & b, 'ior': lambda a, b: a | b, 'ushr': lambda a, b: a >> (b & 31),
       'ishl': lambda a, b: a << (b & 31), 'umin': min, 'umul_high': lambda a, b: a * b >> 32,
       'udiv': lambda a, b: a // b if b else M, 'umod': lambda a, b: a % b if b else M}


class Rows(list):
    """The dwords of a constant buffer view, read four at a time (its heap form)."""


class Texture:
    """What size and level queries of a descriptor return."""
    def __init__(self, size, levels):
        self.size, self.levels = size, levels


def stores(printed, table, view, root, thread, more_ranges=None):
    """{byte address: dword} the thread stores to u0.

    table: {(kind, space): (first register, first entry)} of the descriptor
    table; view(entry): its dwords (Rows for a constant buffer) or a Texture; root: b0's dwords;
    more_ranges: heap range -> byte offset in the heap table.
    """
    slots, ranges = {}, {}
    for kind, space, reg, slot, flags in re.findall(
            r'^BINDING kind (\d+) id \d+ space (\d+) reg (\d+) slot (\d+) flags (\d+)$', printed, re.M):
        kind, space, reg, slot, flags = (int(v) for v in (kind, space, reg, slot, flags))
        if flags & 4:  # the heap itself
            entry = 0
        elif (kind, space) in table and reg >= table[kind, space][0]:
            entry = table[kind, space][1] + reg - table[kind, space][0]
        else:
            continue
        (ranges if flags & 2 else slots)[slot if flags & 2 else (kind, slot)] = entry
    offset_of = more_ranges or (lambda r: 16 * r)
    first = {offset_of(r): entry for r, entry in ranges.items()}
    value, out, stack = {}, {}, {}

    def src(text):
        name, _, swizzle = text.partition('.')
        v = value[name]
        return [v['xyzw'.index(c)] for c in swizzle] if swizzle else v

    def dwords(entry):
        got = view(entry)
        assert isinstance(got, list), f'descriptor {entry} is no buffer'
        return got

    def row(words, at, n=4):
        assert at % 4 == 0
        return [words[at // 4 + i] if at // 4 + i < len(words) else 0 for i in range(n)]

    body = printed[printed.index('block b0:'):]
    lines, at_line, block, came_from = body[:body.index('\n}')].splitlines(), 0, 'b0', None

    def past(i):
        # the line that closes the arm which begins behind line i
        depth = 1
        while depth:
            i += 1
            closes = lines[i].strip()
            depth += closes.startswith('if ') - (closes == '}' or closes == '} else {' and depth == 1)
        return i

    while at_line + 1 < len(lines):
        at_line += 1
        printed_line = lines[at_line]
        flow = re.sub(r'//.*', '', printed_line).strip()
        assert not flow.startswith('loop'), 'a loop'
        if flow.startswith('if '):
            if not src(re.match(r'if (%\d+)', flow)[1])[0]:
                at_line = past(at_line)
            continue
        if flow == '} else {':
            at_line = past(at_line)
            continue
        if flow == '}':
            continue
        if re.fullmatch(r'block b\d+:', flow):
            block, came_from = flow[6:-1], block
            continue
        phi = re.match(r'.*?(%\d+) = phi (.*)', flow)
        if phi:
            value[phi[1]] = src(re.search(r'\b' + came_from + r': (%\d+)', phi[2])[1])
            continue
        line = re.sub(r'\((0x[0-9a-f]+[^)]*|-?\d[^)]*)\)', '', re.sub(r'//.*', '', printed_line)).strip()
        if not line:
            continue
        if line.startswith('@store_ssbo'):
            data, slot, at = re.match(r'@store_ssbo \((%[\w.]+) *, (%\d+) *, (%\d+) *\)', line).groups()
            assert src(slot) == [0] and 'wrmask=' in line
            for c in re.search(r'wrmask=(\w+)', line)[1]:
                out[src(at)[0] + 4 * 'xyzw'.index(c)] = src(data)['xyzw'.index(c)]
            continue
        if line.startswith('@store_scratch'):
            data, at = re.match(r'@store_scratch \((%[\w.]+) *, (%\d+) *\)', line).groups()
            for c in re.search(r'wrmask=(\w+)', line)[1]:
                stack[src(at)[0] + 4 * 'xyzw'.index(c)] = src(data)['xyzw'.index(c)]
            continue
        if '@load_scratch ' in line:
            dest, at = re.search(r'(%\d+) = @load_scratch \((%\d+) *\)', line).groups()
            width = int((re.search(r'32x(\d)', line) or [0, 1])[1])
            value[dest] = [stack.get(src(at)[0] + 4 * i) for i in range(width)]
            continue
        if '@load_ssbo ' in line:  # a raw SRV slot follows the 16 UAV shader buffers (DXBC_SRV_SSBO_BASE)
            dest, slot, at = re.search(r'(%\d+) = @load_ssbo \((%\d+) *, (%\d+) *\)', line).groups()
            value[dest] = row(dwords(slots[SRV, src(slot)[0] - 16]), src(at)[0], int((re.search(r'32x(\d)', line) or [0, 1])[1]))
            continue
        dest, op, rest = re.match(r'(?:con |div )?\s*(?:32|1)\S*\s+(%\d+) = (?:\(u?int32\))?(\S+) ?(.*)', line).groups()
        names = re.findall(r'%\d+(?:\.\w+)?', rest)
        if op == 'load_const':
            value[dest] = [int(v, 16) for v in re.findall(r'0x[0-9a-f]+', printed_line.split('load_const')[1].split('=')[0])]
        elif op == 'mov':
            value[dest] = src(names[0])
        elif op in ('vec2', 'vec3', 'vec4'):
            value[dest] = [src(n)[0] for n in names]
        elif op in OPS:
            a, b = (src(n) for n in names)
            value[dest] = [OPS[op](x, y) & M for x, y in zip(a, b)]
        elif op == 'undefined':
            value[dest] = [None] * 4
        elif op == 'ilt':
            a, b = ((v ^ 1 << 31) for v in (src(names[0])[0], src(names[1])[0]))
            value[dest] = [a < b]
        elif op == '@load_global_invocation_id':
            value[dest] = [thread, 0, 0]
        elif op == '@bindless_image_agx':
            entry, rem = divmod(src(names[0])[0], STRIDE)
            assert rem == TEXTURE, rem
            value[dest] = [entry]
        elif op == '@load_ubo':
            slot, at = src(names[0])[0], src(names[1])[0]
            if slot == HEAP_TABLE:
                value[dest] = [first[at], 0, 0, 0]
            elif (CBV, slot) in slots:
                value[dest] = row(dwords(slots[CBV, slot]), at)
            else:
                assert slot == 0, f'constant buffer slot {slot}'
                value[dest] = row(root, at)
        elif op in ('txf', 'txs', 'query_levels'):
            srcs = {kind: src(n)[0] for n, kind in re.findall(r'(%\d+(?:\.\w+)?) *\((\w+)\)', rest)}
            base = int(re.search(r'(\d+) \(texture\)', rest)[1])
            entry = srcs['texture_handle'] if 'texture_handle' in srcs else slots[SRV, base + srcs.get('texture_offset', 0) & M]
            got = view(entry)
            if op == 'txf':
                texel = 4 if isinstance(got, Rows) else 1
                value[dest] = row(dwords(entry), srcs['coord'] * 4 * texel, texel) + [0] * (4 - texel)
            elif isinstance(got, Texture):
                value[dest] = [got.levels] if op == 'query_levels' else list(got.size)
            else:
                assert op == 'txs'
                value[dest] = [len(got)]
        else:
            raise AssertionError(line)
    return out
