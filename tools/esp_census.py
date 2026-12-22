#!/usr/bin/env python3
"""Read-only census of the m1n1 boot files on the Air's disks, run from the bench Mac while Windows is up.

    python3 tools/esp_census.py --ssh /path/to/airssh

Windows only opens \\\\.\\PhysicalDriveN for reading and returns the byte ranges asked for.  The partition table and FAT32
are parsed here.  So nothing is mounted, no drive letter or mount point is added, and the disk handle cannot write.
(A normal file read through Windows could update the FAT last-access date; this does not.)
The only file activity in Windows is PowerShell's own temporary files for Add-Type in the user's TEMP folder on C:.

Every partition is listed.  A candidate is a FAT32 volume labelled "EFI - SECON" or one holding a boot.bin.
PASS needs exactly one candidate, with that label, and exactly one boot.bin, in m1n1.  Anything else is STOP (exit 1).
A drive without a medium, or one that has no size in Windows and cannot be read, is listed and skipped.
macOS volumes (APFS) are listed but not searched: m1n1 copies inside Preboot are not visible to this tool.

--image FILE reads a raw disk image instead of the Air (for tests).
"""

from __future__ import annotations

import argparse
import base64
import binascii
from dataclasses import dataclass
import hashlib
from pathlib import Path
import struct
import subprocess
import uuid

LABEL = "EFI - SECON"
MIB = 1 << 20
CHUNK = 4 * MIB
ESP_TYPE = uuid.UUID("c12a7328-f81f-11d2-ba4b-00a0c93ec93b")
BASIC_TYPE = uuid.UUID("ebd0a0a2-b9e5-4433-87c0-68b6b72699c7")

LIST_PS = r"""
$ErrorActionPreference='Stop'
Get-CimInstance Win32_DiskDrive | Sort-Object Index | ForEach-Object { 'DISK {0} {1}' -f $_.Index, $_.Size }
'END'
"""

# stdin: "<disk>" then "<offset> <length>" lines, all sector aligned.  GENERIC_READ, share read+write, OPEN_EXISTING.
READ_PS = r"""
$ErrorActionPreference='Stop'
Add-Type -Namespace W -Name K -MemberDefinition @'
[DllImport("kernel32.dll", SetLastError=true, CharSet=CharSet.Unicode)]
public static extern Microsoft.Win32.SafeHandles.SafeFileHandle CreateFileW(string n, uint a, uint s, IntPtr p, uint c, uint f, IntPtr t);
'@
$q = [Console]::In.ReadToEnd().Split([char[]]"`r`n", [StringSplitOptions]::RemoveEmptyEntries)
$h = [W.K]::CreateFileW('\\.\PhysicalDrive' + [int]$q[0], [uint32]2147483648, 3, [IntPtr]::Zero, 3, 0, [IntPtr]::Zero)
if ($h.IsInvalid) { 'ERROR 8007{0:X4}' -f [Runtime.InteropServices.Marshal]::GetLastWin32Error(); throw 'open failed' }
$f = New-Object IO.FileStream($h, [IO.FileAccess]::Read, 4096)
try {
  foreach ($r in $q[1..($q.Length - 1)]) {
    $o, $n = $r.Split(' ')
    $b = New-Object byte[] ([int]$n)
    [void]$f.Seek([int64]$o, [IO.SeekOrigin]::Begin)
    $g = 0
    while ($g -lt $b.Length) { $k = $f.Read($b, $g, $b.Length - $g); if ($k -le 0) { throw 'short read' }; $g += $k }
    [Console]::Out.WriteLine('DATA ' + [Convert]::ToBase64String($b))
  }
} catch { 'ERROR {0:X8}' -f $_.Exception.GetBaseException().HResult; throw } finally { $f.Close() }
'END'
"""


class CensusError(RuntimeError):
    """The disk could not be read or parsed completely."""


class NoMediumError(CensusError):
    """The drive holds no medium."""


NO_MEDIUM = {"ERROR 80070015", "ERROR 80070458"}  # ERROR_NOT_READY, ERROR_NO_MEDIA_IN_DRIVE


class ImageReader:
    def __init__(self, path: Path):
        self.path = path

    def disks(self) -> list[tuple[int, int]]:
        return [(0, self.path.stat().st_size)]

    def read(self, disk: int, ranges: list[tuple[int, int]]) -> list[bytes]:
        out = []
        with self.path.open("rb") as stream:
            for offset, length in ranges:
                stream.seek(offset)
                data = stream.read(length)
                if len(data) != length:
                    raise CensusError("short read")
                out.append(data)
        return out


class SshReader:
    def __init__(self, ssh: str):
        self.ssh = ssh

    def _run(self, script: str, stdin: str) -> list[str]:
        encoded = base64.b64encode(script.encode("utf-16-le")).decode()
        try:
            result = subprocess.run([self.ssh, f"powershell -NoProfile -NonInteractive -EncodedCommand {encoded}"],
                                    input=stdin, capture_output=True, text=True, timeout=180, check=False)
        except (OSError, subprocess.TimeoutExpired) as exc:
            raise CensusError(f"ssh: {exc}") from exc
        lines = [line.strip() for line in result.stdout.splitlines() if line.strip()]
        if NO_MEDIUM & set(lines):
            raise NoMediumError("no medium")
        if result.returncode or not lines or lines[-1] != "END":
            raise CensusError(f"Windows side failed, rc={result.returncode}: {result.stderr.strip()[-400:]}")
        return lines[:-1]

    def disks(self) -> list[tuple[int, int | None]]:
        """(number, size); the size is None when Windows reports none."""
        out = []
        for line in self._run(LIST_PS, ""):
            tag, *fields = line.split()
            if tag != "DISK" or len(fields) not in (1, 2) or not all(field.isdigit() for field in fields):
                raise CensusError(f"unexpected disk line: {line}")
            out.append((int(fields[0]), int(fields[1]) if len(fields) == 2 else None))
        if not out:
            raise CensusError("Windows listed no disk")
        return out

    def read(self, disk: int, ranges: list[tuple[int, int]]) -> list[bytes]:
        lines = self._run(READ_PS, "\n".join([str(disk)] + [f"{o} {n}" for o, n in ranges]) + "\n")
        try:
            out = [base64.b64decode(line.removeprefix("DATA "), validate=True) for line in lines]
        except binascii.Error as exc:
            raise CensusError(f"damaged transfer: {exc}") from exc
        if [len(data) for data in out] != [length for _, length in ranges]:
            raise CensusError("Windows returned other lengths than asked for")
        return out


@dataclass
class Partition:
    disk: int
    number: int
    kind: uuid.UUID
    name: str
    start: int
    size: int


def partitions(reader, disk: int) -> list[Partition]:
    head = reader.read(disk, [(0, 8192)])[0]
    sector = next((s for s in (512, 4096) if head[s:s + 8] == b"EFI PART"), None)
    if sector is None:
        raise CensusError(f"disk {disk}: no GPT")
    table, count, entry = struct.unpack_from("<QII", head, sector + 72)
    if not (128 <= entry <= 4096 and count <= 1024):
        raise CensusError(f"disk {disk}: strange GPT header")
    length = -(-count * entry // 4096) * 4096
    raw, out = reader.read(disk, [(table * sector, length)])[0], []
    for i in range(count):
        kind, _, first, last, _, name = struct.unpack_from("<16s16sQQQ72s", raw, i * entry)
        if any(kind):
            out.append(Partition(disk, i + 1, uuid.UUID(bytes_le=kind), name.decode("utf-16-le", "replace").split("\0")[0],
                                 first * sector, (last - first + 1) * sector))
    return out


class Fat32:
    def __init__(self, reader, part: Partition, boot: bytes):
        self.reader, self.part = reader, part
        self.sector, self.per_cluster, reserved, fats = struct.unpack_from("<HBHB", boot, 11)
        sectors, fat_sectors = struct.unpack_from("<II", boot, 32)
        self.root = struct.unpack_from("<I", boot, 44)[0]
        if self.sector not in (512, 1024, 2048, 4096) or not self.per_cluster or not fats or not fat_sectors:
            raise CensusError("strange FAT32 boot sector")
        self.cluster = self.sector * self.per_cluster
        self.data = (reserved + fats * fat_sectors) * self.sector
        self.clusters = (sectors - reserved - fats * fat_sectors) // self.per_cluster
        if self.clusters <= 0 or sectors * self.sector > part.size or (self.clusters + 2) * 4 > fat_sectors * self.sector:
            raise CensusError("FAT32 geometry does not fit its partition")
        raw = b"".join(self._get(reserved * self.sector, fat_sectors * self.sector))
        self.fat = [v & 0x0FFFFFFF for v in struct.unpack_from(f"<{self.clusters + 2}I", raw)]
        self.free = self.fat[2:].count(0) * self.cluster

    def _get(self, offset: int, length: int) -> list[bytes]:
        """Read in 4 MiB pieces, 4 KiB aligned at both ends as raw disk reads need."""
        out, at, end = [], self.part.start + offset, self.part.start + offset + length
        while at < end:
            stop = min(end, at + CHUNK)
            low, high = at // 4096 * 4096, -(-stop // 4096) * 4096
            out.append(self.reader.read(self.part.disk, [(low, high - low)])[0][at - low:stop - low])
            at = stop
        return out

    def chain(self, first: int) -> bytes:
        clusters, seen, current = [], set(), first
        while current < 0x0FFFFFF8:
            if not 2 <= current < self.clusters + 2 or current in seen:
                raise CensusError("broken FAT chain")
            seen.add(current)
            clusters.append(current)
            current = self.fat[current]
        out, i = [], 0
        while i < len(clusters):
            j = i
            while j + 1 < len(clusters) and clusters[j + 1] == clusters[j] + 1:
                j += 1
            out += self._get(self.data + (clusters[i] - 2) * self.cluster, (j - i + 1) * self.cluster)
            i = j + 1
        return b"".join(out)

    def entries(self, first: int):
        """Yield (name, attributes, first cluster, size) of one directory."""
        raw, long = self.chain(first), []
        for at in range(0, len(raw), 32):
            item = raw[at:at + 32]
            if item[0] == 0:
                return
            if item[0] == 0xE5:
                long = []
            elif item[11] == 0x0F:
                long.insert(0, item[1:11] + item[14:26] + item[28:32])
            else:
                base, ext = item[:8].decode("cp437").rstrip(), item[8:11].decode("cp437").rstrip()
                name = base + ("." + ext if ext else "")
                if long:
                    name = b"".join(long).decode("utf-16-le", "replace").split("\0")[0]
                long = []
                high, low, size = struct.unpack("<H4xHI", item[20:32])
                yield (item[:11].decode("cp437").rstrip() if item[11] & 0x08 else name), item[11], high << 16 | low, size

    def label(self) -> str:
        return next((name for name, attr, _, _ in self.entries(self.root) if attr & 0x08), "")

    def walk(self):
        """Yield (path, first cluster, size) of every file."""
        todo, seen = [("", self.root)], set()
        while todo:
            path, first = todo.pop()
            if first in seen:
                raise CensusError("directory loop")
            seen.add(first)
            for name, attr, cluster, size in self.entries(first):
                if attr & 0x08 or name in (".", ".."):
                    continue
                if attr & 0x10:
                    todo.append((path + name + "\\", cluster))
                else:
                    yield path + name, cluster, size

    def sha256(self, first: int, size: int) -> str:
        """Hash of the content, read twice."""
        hashes = set()
        for _ in range(2):
            data = self.chain(first) if size else b""
            if len(data) < size:
                raise CensusError("file shorter than its directory entry")
            hashes.add(hashlib.sha256(data[:size]).hexdigest())
        if len(hashes) != 1:
            raise CensusError("two reads of the same file differ")
        return hashes.pop()


def census(reader, say=print) -> list[str]:
    """Print the census; return the reasons to stop (empty = PASS)."""
    stops, candidates, boots = [], 0, []
    for disk, size in reader.disks():
        try:
            table = partitions(reader, disk)
        except NoMediumError:
            say(f"DISK {disk}: no medium, skipped")
            continue
        except CensusError as exc:
            if size is None:  # a USB reader without a card: Windows gives neither a size nor data
                say(f"DISK {disk}: Windows reports no size and it cannot be read, skipped ({exc})")
                continue
            say(f"DISK {disk} {size} B: {exc}")
            stops.append(f"disk {disk} not readable as GPT")
            continue
        say(f"DISK {disk} {size} B, {len(table)} partitions")
        for part in table:
            where = f"disk {disk} partition {part.number}"
            line = f"  {where} {part.size // MIB} MiB '{part.name}'"
            boot = reader.read(disk, [(part.start, 4096)])[0]
            if boot[82:90] != b"FAT32   " or boot[510:512] != b"\x55\xaa":
                kind = "NTFS" if boot[3:11] == b"NTFS    " else "APFS" if boot[32:36] == b"NXSB" else "not FAT32"
                say(f"{line}: {kind}, not searched")
                if part.kind == ESP_TYPE or (part.kind == BASIC_TYPE and boot[54:57] == b"FAT"):
                    stops.append(f"{where} is an EFI or FAT partition this tool cannot read")
                continue
            try:
                volume = Fat32(reader, part, boot)
                label, files = volume.label(), list(volume.walk())
                found = [f for f in files if f[0].rsplit("\\", 1)[-1].lower() == "boot.bin"]
                is_candidate = label == LABEL or bool(found)
                say(f"{line}: FAT32 '{label}', free {volume.free} B{', CANDIDATE' if is_candidate else ''}")
                if not is_candidate:
                    continue
                candidates += 1
                if label != LABEL:
                    stops.append(f"{where} has a boot.bin but the label is '{label}'")
                for path, first, length in sorted(files):
                    folder, _, name = path.lower().rpartition("\\")
                    if folder == "m1n1" or "m1n1" in name or name == "boot.bin":
                        say(f"    {path} {length} B sha256 {volume.sha256(first, length)}")
                boots += [f"{where}: {path}" for path, _, _ in found]
                if found and not any(path.lower() == "m1n1\\boot.bin" for path, _, _ in found):
                    stops.append(f"{where} has no m1n1\\boot.bin")
            except CensusError as exc:
                stops.append(f"{where}: {exc}")
    if candidates != 1:
        stops.append(f"{candidates} candidate partitions, expected 1")
    if len(boots) != 1:
        stops.append(f"{len(boots)} boot.bin files, expected 1: {'; '.join(boots) or 'none'}")
    return stops


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--ssh", help="airssh wrapper")
    source.add_argument("--image", type=Path, help="raw disk image, for tests")
    args = parser.parse_args()
    try:
        stops = census(ImageReader(args.image) if args.image else SshReader(args.ssh))
    except CensusError as exc:
        stops = [str(exc)]
    for reason in stops:
        print(f"STOP: {reason}")
    print("ESP_CENSUS " + ("STOP" if stops else "PASS"))
    return 1 if stops else 0


if __name__ == "__main__":
    raise SystemExit(main())
