"""tools/esp_census.py: read-only search for m1n1 boot files, on synthetic GPT + FAT32 disks with 4 KiB sectors."""

import base64
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.esp_census import (BASIC_TYPE, ESP_TYPE, READ_PS, CensusError, ImageReader, SshReader,  # noqa: E402
                              census)  # noqa: E402

SECTOR, CLUSTERS, EOC = 4096, 200, 0x0FFFFFFF


def entry(name, attr, cluster, size):
    return struct.pack("<11sB8xH4xHI", name, attr, cluster >> 16, cluster & 0xFFFF, size)


def fat32(label, files):
    """One sector per cluster. files: {(folder8.3, name8.3): data}. File clusters are laid out with a gap."""
    fat, data, nxt = [EOC, EOC] + [0] * CLUSTERS, {}, 3

    def put(content, gap=False):
        nonlocal nxt
        pieces, chain = [content[i:i + SECTOR] for i in range(0, len(content), SECTOR)] or [b""], []
        for i, piece in enumerate(pieces):
            nxt += 1 if gap and i == 1 else 0
            chain.append(nxt)
            data[nxt] = piece.ljust(SECTOR, b"\0")
            nxt += 1
        for a, b in zip(chain, chain[1:] + [EOC]):
            fat[a] = b
        return chain[0]

    root = entry(label.encode().ljust(11), 0x08, 0, 0)
    for folder in sorted({f for f, _ in files}):
        body = b"".join(entry(name, 0x20, put(content, True), len(content))
                        for (where, name), content in files.items() if where == folder)
        root += entry(folder, 0x10, put(body), 0)
    fat[2], data[2] = EOC, root.ljust(SECTOR, b"\0")
    boot = bytearray(SECTOR)
    struct.pack_into("<HBHB", boot, 11, SECTOR, 1, 1, 2)
    struct.pack_into("<II", boot, 32, 3 + CLUSTERS, 1)
    struct.pack_into("<I", boot, 44, 2)
    boot[82:90], boot[510:512] = b"FAT32   ", b"\x55\xaa"
    table = struct.pack(f"<{len(fat)}I", *fat).ljust(SECTOR, b"\0")
    return bytes(boot) + table * 2 + b"".join(data.get(c, bytes(SECTOR)) for c in range(2, CLUSTERS + 2)), fat.count(0)


def disk(*volumes):
    """GPT disk; volumes: (type GUID, bytes)."""
    table, body, at = b"", b"", 3
    for kind, content in volumes:
        sectors = len(content) // SECTOR
        table += struct.pack("<16s16sQQQ72s", kind.bytes_le, b"\1" * 16, at, at + sectors - 1, 0, "part".encode("utf-16-le"))
        body, at = body + content, at + sectors
    head = struct.pack("<8s64xQII", b"EFI PART", 2, 4, 128)
    return bytes(SECTOR) + head.ljust(SECTOR, b"\0") + table.ljust(SECTOR, b"\0") + body


M1N1, BOOT = b"M1N1       ", b"BOOT    BIN"
IMAGE = bytes(range(256)) * 50


class EspCensusTests(unittest.TestCase):
    def run_census(self, raw):
        lines = []
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "disk.img"
            path.write_bytes(raw)
            stops = census(ImageReader(path), lines.append)
            self.assertEqual(path.read_bytes(), raw)
        return stops, "\n".join(lines)

    def test_one_labelled_candidate_passes_with_hash_and_free_space(self):
        volume, free = fat32("EFI - SECON", {(M1N1, BOOT): IMAGE})
        other, _ = fat32("WINESP", {(b"EFI        ", b"A       EFI"): b"x"})
        stops, text = self.run_census(disk((ESP_TYPE, volume), (ESP_TYPE, other)))
        self.assertEqual(stops, [])
        self.assertIn(hashlib.sha256(IMAGE).hexdigest(), text)
        self.assertIn(f"free {free * SECTOR} B, CANDIDATE", text)
        self.assertEqual(text.count("CANDIDATE"), 1)

    def test_everything_doubtful_stops(self):
        good, _ = fat32("EFI - SECON", {(M1N1, BOOT): IMAGE})
        renamed, _ = fat32("OTHER", {(M1N1, BOOT): IMAGE})
        empty, _ = fat32("EFI - SECON", {(M1N1, b"NOTES   TXT"): b"x"})
        twice, _ = fat32("EFI - SECON", {(M1N1, BOOT): IMAGE, (b"OLD        ", BOOT): b"old"})
        loop = bytearray(good)
        struct.pack_into("<I", loop, SECTOR + 3 * 4, 3)  # boot.bin's first cluster now points at itself
        cases = {
            "two partitions": disk((ESP_TYPE, good), (ESP_TYPE, renamed)),
            "wrong label only": disk((ESP_TYPE, renamed)),
            "label without boot.bin": disk((ESP_TYPE, empty)),
            "two boot.bin in one partition": disk((ESP_TYPE, twice)),
            "unreadable EFI partition next to a good one": disk((ESP_TYPE, good), (ESP_TYPE, bytes(SECTOR * 4))),
            "damaged FAT chain": disk((ESP_TYPE, bytes(loop))),
            "no GPT": bytes(SECTOR * 8),
            "nothing found": disk((BASIC_TYPE, bytes(SECTOR * 4))),
        }
        for name, raw in cases.items():
            with self.subTest(name):
                self.assertNotEqual(self.run_census(raw)[0], [])

    def test_drive_without_a_size(self):
        """The Air lists an empty USB reader as "DISK 1 " (first run, 2026-12-22)."""
        volume, _ = fat32("EFI - SECON", {(M1N1, BOOT): IMAGE})
        raw = disk((ESP_TYPE, volume))
        raw += bytes(-len(raw) % 8192)
        with tempfile.TemporaryDirectory() as directory:
            ssh, image = Path(directory) / "ssh", Path(directory) / "disk.img"
            image.write_bytes(raw)
            for error, size, expected in (("80070015", "", []), ("80070005", "", []),
                                          ("80070005", "4096", ["disk 1 not readable as GPT"])):
                ssh.write_text(f"""#!{sys.executable}
import base64, sys
script = base64.b64decode(sys.argv[1].split()[-1]).decode("utf-16-le")
if "Win32_DiskDrive" in script:
    print("DISK 0 {len(raw)}\\r\\nDISK 1 {size}\\r\\nEND\\r")
    sys.exit()
number, *ranges = sys.stdin.read().splitlines()
if number == "1":
    print("ERROR {error}")
    sys.exit(1)
with open({str(image)!r}, "rb") as stream:
    for line in ranges:
        offset, length = map(int, line.split())
        stream.seek(offset)
        print("DATA " + base64.b64encode(stream.read(length)).decode())
print("END")
""")
                ssh.chmod(0o755)
                lines = []
                self.assertEqual(census(SshReader(str(ssh)), lines.append), expected)
                self.assertIn(hashlib.sha256(IMAGE).hexdigest(), "\n".join(lines))
                skipped = [line for line in lines if line.startswith("DISK 1:") and "skipped" in line]
                self.assertEqual(len(skipped), 0 if expected else 1)

    def test_strange_disk_list_stops(self):
        reader = SshReader("unused")
        for lines in ([], ["DISK"], ["DISK x 5"], ["DISK 0 1 2"], ["noise"]):
            reader._run = lambda script, stdin, lines=lines: lines
            with self.subTest(lines), self.assertRaises(CensusError):
                reader.disks()

    def test_windows_side_only_opens_for_reading(self):
        self.assertIn("[uint32]2147483648, 3, [IntPtr]::Zero, 3,", READ_PS)  # GENERIC_READ ... OPEN_EXISTING
        for word in ("Write(", "Set-", "Add-PartitionAccessPath", "mountvol", "FileAccess]::ReadWrite"):
            self.assertNotIn(word, READ_PS)
        self.assertLess(len(base64.b64encode(READ_PS.encode("utf-16-le"))), 8000)  # cmd.exe command line limit


if __name__ == "__main__":
    unittest.main()
