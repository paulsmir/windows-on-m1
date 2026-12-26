"""Finds enum bit-fields that change their value under the Windows ABI.

clang-cl follows the MSVC ABI: an enum without a fixed underlying type is an
int, and so a bit-field of it is signed. A field of n bits then holds no value
of 2^(n-1) or more. scan() lists the enum bit-fields of C sources, typedef'd
enums and lists of declarators included, with the largest enumerator."""
import re
import sys
from pathlib import Path

COMMENT = re.compile(r'/\*.*?\*/|//[^\n]*', re.S)
ENUM = re.compile(r'(typedef\s+)?\benum\s+(?:(?:PACKED|ENUM_PACKED|__attribute__\s*\(\(.*?\)\))\s+)?(\w+)?\s*(:\s*\w+\s*)?\{(.*?)\}([^;{}]*);', re.S)
ALIAS = re.compile(r'\btypedef\s+enum\s+(\w+)\s+(\w+)\s*;')
FIELD = re.compile(r'(?<![\w.>])((?:const\s+|volatile\s+)*)(enum\s+)?([A-Za-z_]\w*)\s+((?:\w+\s*:\s*[^:;,{}?()=]+,\s*)*\w+\s*:\s*[^:;,{}?()=]+);')
DEFINE = re.compile(r'^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+(\(?-?[\w \t<|+()-]+\)?)[ \t]*$', re.M)


def sources(paths):
    for path in paths:
        path = Path(path)
        for file in ([path] if path.is_file() else sorted(path.rglob('*'))):
            if file.suffix in ('.h', '.c', '.cpp', '.hpp', '.cc', '.inc') and file.is_file():
                yield file


def number(expression, names):
    expression = ' '.join(expression.split())
    expression = re.sub(r'\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b', r'\1', expression)
    expression = re.sub(r'\b(?:BITFIELD_BIT|BIT)\s*\(', '1<<(', expression)
    expression = re.sub(r'\b0(?=[0-7]+\b)', '0o', expression)
    try:
        return int(eval(expression, {'__builtins__': {}}, names))
    except Exception:
        return None


class Enums:
    def __init__(self, texts):
        """largest value by name: None when an enumerator could not be evaluated"""
        self.names, self.largest, self.fixed = {}, {}, set()
        for text in texts:
            for name, value in DEFINE.findall(text):
                value = number(value, self.names)
                if value is not None:
                    self.names.setdefault(name, value)
        for _ in range(3):  # an enumerator may name one of a later file
            for text in texts:
                for m in ENUM.finditer(text):
                    self.add(m)
        for text in texts:
            for tag, alias in ALIAS.findall(text):
                self.largest[alias] = self.largest.get('enum ' + tag)

    def add(self, m):
        typedef, tag, fixed, body, tail = m.groups()
        body = re.sub(r'^[ \t]*#[^\n]*', '', body, flags=re.M)
        value, largest, known = -1, 0, True
        for item in body.split(','):
            part = item.strip().split('=', 1)
            if not part[0]:
                continue
            value = number(part[1], self.names) if len(part) == 2 else None if value is None else value + 1
            if value is None:
                known = False
                continue
            name = re.match(r'\w+', part[0])
            if name:
                self.names[name.group(0)] = value
            largest = max(largest, value)
        keys = ['enum ' + tag] if tag else []
        if typedef:
            keys += re.findall(r'\w+', tail)[-1:]
        for key in keys:
            self.largest[key] = largest if known else None
            if fixed:
                self.fixed.add(key)


def scan(paths, skip=lambda path: False):
    """[(file, type, field, width, largest)] of every enum bit-field; largest None: not evaluated"""
    texts = {f: COMMENT.sub(' ', f.read_text(encoding='utf-8', errors='replace')) for f in sources(paths) if not skip(f)}
    enums = Enums(list(texts.values()))
    found = []
    for file, text in texts.items():
        for _, tag, name, fields in FIELD.findall(text):
            key = ('enum ' if tag else '') + name
            if key in enums.fixed or (not tag and key not in enums.largest):
                continue
            for field in fields.split(','):
                field, width = (x.strip() for x in field.split(':'))
                found.append((str(file), key, field, number(width, enums.names), enums.largest.get(key)))
    return found


def overflows(entry):
    _, _, _, width, largest = entry
    return width is None or largest is None or largest >= 1 << (width - 1)


if __name__ == '__main__':
    for entry in scan(sys.argv[1:]):
        print('OVERFLOWS' if overflows(entry) else 'fits     ', *entry)
