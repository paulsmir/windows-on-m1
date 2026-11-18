#!/usr/bin/env python3
"""Source hash of the AppleAudio driver binary's inputs, for the package registry.

The hash covers every tracked file that the Windows package build compiles or packages into the .sys/.inf:
drivers/audio/windows/{src,include}, the project files and INF/RC at drivers/audio/windows/, and
drivers/audio/common/{src,include}.  Tests, scripts and docs are excluded.  Hash = sha256 over the sorted
"path NUL sha256(content) LF" lines, so it can be computed from a commit (git objects) or from the work tree.

  driver_source_hash.py              # work tree
  driver_source_hash.py <commit>     # a commit
"""
import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PREFIXES = ("drivers/audio/windows/src/", "drivers/audio/windows/include/", "drivers/audio/common/src/",
            "drivers/audio/common/include/")
TOP = "drivers/audio/windows/"


def included(path):
    if path.startswith(PREFIXES):
        return True
    return path.startswith(TOP) and "/" not in path[len(TOP):] and path.rsplit(".", 1)[-1] in (
        "inf", "rc", "vcxproj", "filters", "props")


def _git(*args):
    return subprocess.check_output(["git", "-C", str(ROOT), *args])


def _digest(items):
    h = hashlib.sha256()
    for path, content in sorted(items):
        h.update(path.encode() + b"\0" + hashlib.sha256(content).hexdigest().encode() + b"\n")
    return h.hexdigest()


def commit_hash(commit):
    out = _git("ls-tree", "-r", "--full-tree", commit, "--", "drivers/audio/windows", "drivers/audio/common").decode()
    items = []
    for line in out.splitlines():
        meta, path = line.split("\t", 1)
        if included(path):
            items.append((path, _git("cat-file", "blob", meta.split()[2])))
    return _digest(items)


def worktree_hash():
    files = _git("ls-files", "--", "drivers/audio/windows", "drivers/audio/common").decode().splitlines()
    return _digest((p, (ROOT / p).read_bytes()) for p in files if included(p) and (ROOT / p).exists())


if __name__ == "__main__":
    print(commit_hash(sys.argv[1]) if len(sys.argv) > 1 else worktree_hash())
