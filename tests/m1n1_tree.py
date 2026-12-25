"""The m1n1 source tree of the host tests.

`AGX_M1N1_SOURCE` names a m1n1 checkout (it needs `src`, for some tests also
`tests`); without it the submodule `m1n1_windows` is used. The m1n1 headers
include `../../drivers/apple-agx/shared/...`, so a tree outside this repository
is staged file by file next to a link to this repository's `drivers`.
"""
import atexit
import os
import shutil
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
_staged = {}


def available():
    named = os.environ.get("AGX_M1N1_SOURCE")
    return (Path(named) if named else ROOT / "m1n1_windows").joinpath("src").is_dir()


def m1n1_tree(root=ROOT):
    """Directory with m1n1's `src` whose `../../drivers` is `root`'s."""
    named = os.environ.get("AGX_M1N1_SOURCE")
    root = Path(root).resolve()
    origin = Path(named).resolve() if named else root / "m1n1_windows"
    if not (origin / "src").is_dir():
        raise FileNotFoundError(
            f"no m1n1 source in {origin}: set AGX_M1N1_SOURCE or check out m1n1_windows")
    if origin == root / "m1n1_windows":
        return origin
    key = (origin, root)
    if key not in _staged:
        top = Path(tempfile.mkdtemp(prefix="agx-m1n1-tree-"))
        atexit.register(shutil.rmtree, top, True)
        (top / "drivers").symlink_to(root / "drivers")
        for part in ("src", "tests"):
            if (origin / part).is_dir():
                shutil.copytree(origin / part, top / "m1n1_windows" / part,
                                copy_function=os.symlink)
        _staged[key] = top / "m1n1_windows"
    return _staged[key]


def m1n1_path(relative=""):
    """A path in that tree; the (missing) submodule path when there is none."""
    return (m1n1_tree() if available() else ROOT / "m1n1_windows") / relative


def live_additive_source():
    """The broker candidate with live additive publication (m1n1 7cce5a0e,
    not in the production line): Q22_M1N1_SOURCE, else the m1n1 above."""
    source = Path(os.environ.get("Q22_M1N1_SOURCE") or m1n1_path())
    header = source / "src/hv_agx_gpuva_v5.h"
    if "live_additive" not in header.read_text():
        raise unittest.SkipTest(f"{source} has no live additive publication: "
                                "set Q22_M1N1_SOURCE to m1n1 7cce5a0e")
    return source
