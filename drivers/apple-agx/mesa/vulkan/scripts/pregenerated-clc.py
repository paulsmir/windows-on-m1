"""Stand-in for mesa_clc, vtn_bindgen2 and asahi_clc in the Windows build.

Those tools need LLVM and SPIRV-LLVM-Translator. Their outputs for the pinned
Mesa were generated once on the Mac; this script copies them after checking the
SHA-256 values in ../pregenerated.lock.json.

  pregenerated-clc.py mesa_clc -o OUT.spv --depfile DEP inputs... -- flags
  pregenerated-clc.py vtn_bindgen2 IN.spv OUT.cpp OUT.h
  pregenerated-clc.py asahi_clc IN.spv OUT.h OUT.c
"""
import hashlib
import json
import os
import shutil
import sys
from pathlib import Path

LOCK = Path(__file__).resolve().parent.parent / 'pregenerated.lock.json'


# The helper kernel takes no arguments: a zero-sized struct in GNU C, which the
# Microsoft ABI does not have. Dispatch the zero bytes explicitly.
HELPER = [
    ('struct libagx_helper_args {\n} PACKED;',
     'struct libagx_helper_args {\n   uint8_t host_placeholder;\n} PACKED;', 1),
    ('static_assert(sizeof(struct libagx_helper_args) == 0, "");\n', '', 1),
    ('LIBAGX_HELPER, &_args, sizeof(_args));', 'LIBAGX_HELPER, &_args, 0);', 2),
]


def provide(output):
    source = Path(os.environ['AGX_VK_PREGENERATED']) / Path(output).name
    expected = json.loads(LOCK.read_text())['files'][source.name]
    actual = hashlib.sha256(source.read_bytes()).hexdigest()
    if actual != expected:
        raise SystemExit(f'{source.name}: sha256 {actual}, expected {expected}')
    if source.name != 'libagx_shaders.h':
        shutil.copyfile(source, output)
        return
    text = source.read_bytes().decode()
    for old, new, count in HELPER:
        if text.count(old) != count:
            raise SystemExit('libagx_shaders.h: anchor mismatch: ' + old)
        text = text.replace(old, new)
    Path(output).write_bytes(text.encode())


def main(argv):
    tool, args = argv[0], argv[1:]
    if tool == 'mesa_clc':
        provide(args[args.index('-o') + 1])
        Path(args[args.index('--depfile') + 1]).write_text('')
    elif tool in ('vtn_bindgen2', 'asahi_clc'):
        provide(args[1])
        provide(args[2])
    else:
        raise SystemExit('unknown tool ' + tool)


if __name__ == '__main__':
    main(sys.argv[1:])
