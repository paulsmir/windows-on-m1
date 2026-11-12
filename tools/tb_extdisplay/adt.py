"""Minimal read-only parser for the Apple Device Tree (ADT) blob.

Format (as consumed by m1n1 src/adt.c): each node is ``u32 nprops, u32
nchildren``, followed by ``nprops`` properties and then ``nchildren`` child
nodes.  A property is a 32-byte NUL-padded name, a ``u32`` length whose bit 31
is a flag (template/placeholder) and the value padded to 4 bytes.

Pure standard library so it runs on the Mac without extra packages.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Dict, Iterator, List, Optional, Tuple

_LEN_MASK = 0x7FFFFFFF


@dataclass
class AdtNode:
    name: str
    props: Dict[str, bytes] = field(default_factory=dict)
    children: List["AdtNode"] = field(default_factory=list)

    def child(self, name: str) -> Optional["AdtNode"]:
        for c in self.children:
            if c.name == name:
                return c
        return None

    def u32(self, prop: str, index: int = 0) -> int:
        return struct.unpack_from("<I", self.props[prop], 4 * index)[0]

    def u32s(self, prop: str) -> List[int]:
        raw = self.props[prop]
        return list(struct.unpack("<%dI" % (len(raw) // 4), raw[: len(raw) // 4 * 4]))

    def string(self, prop: str) -> str:
        return self.props[prop].split(b"\0", 1)[0].decode("ascii", "replace")

    def strings(self, prop: str) -> List[str]:
        return [s.decode("ascii", "replace") for s in self.props[prop].split(b"\0") if s]


def _parse(blob: bytes, off: int) -> Tuple[AdtNode, int]:
    if off + 8 > len(blob):
        raise ValueError("ADT truncated at node header 0x%x" % off)
    nprops, nchildren = struct.unpack_from("<II", blob, off)
    off += 8
    node = AdtNode(name="")
    for _ in range(nprops):
        if off + 36 > len(blob):
            raise ValueError("ADT truncated at property 0x%x" % off)
        raw_name = blob[off : off + 32]
        (length,) = struct.unpack_from("<I", blob, off + 32)
        length &= _LEN_MASK
        off += 36
        if off + length > len(blob):
            raise ValueError("ADT property overruns blob at 0x%x" % off)
        pname = raw_name.split(b"\0", 1)[0].decode("ascii", "replace")
        node.props[pname] = blob[off : off + length]
        off += (length + 3) & ~3
    node.name = node.string("name") if "name" in node.props else ""
    for _ in range(nchildren):
        child, off = _parse(blob, off)
        node.children.append(child)
    return node, off


def load_adt(blob: bytes) -> AdtNode:
    root, end = _parse(blob, 0)
    if end > len(blob):
        raise ValueError("ADT parse ran past end")
    return root


def walk(node: AdtNode, prefix: str = "") -> Iterator[Tuple[str, AdtNode]]:
    for c in node.children:
        path = prefix + "/" + c.name
        yield path, c
        yield from walk(c, path)


def find(root: AdtNode, path: str) -> Optional[AdtNode]:
    node = root
    for part in [p for p in path.split("/") if p]:
        node = node.child(part)
        if node is None:
            return None
    return node
