#!/usr/bin/env python3
"""Finalize a separate receipt after repack; never modify signed package bytes."""
import argparse
import hashlib
import json
import re
from pathlib import Path

INF = 'AppleAgxRenderAdmission.inf'
CATALOG = 'appleagxrenderadmission.cat'
SYS = 'AppleAgxRenderAdmission.sys'
UMD = 'AppleAgxRenderAdmissionUmd.dll'
# In an ARM64X forwarder package UMD is the forwarder and the built ARM64 UMD has this name.
UMD_ARM64 = 'AppleAgxRenderAdmissionUmdArm64.dll'


def inf_copied_files(text):
    """The files that the INF's CopyFiles sections install."""
    section, wanted, files = '', [], {}
    for raw in text.splitlines():
        line = raw.split(';')[0].strip()
        if not line:
            continue
        if line.startswith('[') and line.endswith(']'):
            section = line[1:-1].strip()
            continue
        match = re.match(r'CopyFiles\s*=\s*(.+)$', line, re.I)
        if match:
            wanted += [name.strip() for name in match.group(1).split(',')]
        else:
            files.setdefault(section, []).append(line.split(',')[0].strip())
    if not wanted or any(name not in files for name in wanted):
        raise ValueError('INF CopyFiles section incomplete')
    return [name for part in wanted for name in files[part]]


def finalize(raw_receipt, package, output, script):
    if output.exists():
        raise ValueError('output already exists')
    raw = raw_receipt.read_bytes()
    receipt = json.loads(raw.decode('utf-8-sig'))
    if 'Repackage' in receipt:
        raise ValueError('expected original pre-repack receipt')
    built = dict(receipt['ArtifactSha256'])
    copied = inf_copied_files((package / INF).read_text(encoding='utf-8-sig'))
    extra = {p.name for p in package.iterdir() if p.suffix.lower() in ('.dll', '.sys')} - set(copied)
    if extra:
        raise ValueError('package binary that the INF does not copy: ' + ' '.join(sorted(extra)))
    final = {name: hashlib.sha256((package / name).read_bytes()).hexdigest()
             for name in [INF, CATALOG] + copied}
    for name, original in ((SYS, SYS), (UMD_ARM64 if UMD_ARM64 in copied else UMD, UMD)):
        if final[name] != built[original]:
            raise ValueError('built binary changed: ' + name)
    if hashlib.sha256((package / 'arm64-build.log').read_bytes()).hexdigest() != receipt['BuildLogSha256']:
        raise ValueError('build log changed')
    receipt['Repackage'] = {'Script': script, 'BuiltArtifactSha256': built,
                          'OriginalReceiptSha256': hashlib.sha256(raw).hexdigest()}
    receipt['ArtifactSha256'] = final
    receipt['Verdict'] = 'R85_BUILD_REPACKAGED'
    with output.open('x', encoding='utf-8') as stream:
        json.dump(receipt, stream, indent=2)
        stream.write('\n')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--raw-receipt', type=Path, required=True)
    parser.add_argument('--package', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--script', required=True)
    args = parser.parse_args()
    finalize(args.raw_receipt, args.package, args.output, args.script)
