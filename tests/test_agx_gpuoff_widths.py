"""GPU off (0x400) holds only while PEI reads the AGX base as 64 bits and ACPI as two 32-bit halves."""

import os
from pathlib import Path
import re
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from tools.verify_j313_agx_gpuoff_widths import BASE, WidthContractError, expand_image, verify  # noqa: E402

STANDING_MU = ".local/experiments/MUCPCWIFISMCIRQ01/J313_EFI-mucpcwifismcirq01.fd"
PEI = "Silicon/Apple/T810XFamilyPkg/Library/MemoryInitPeiLib/MemoryInitPeiLib.c"


def aml(access=3, split=True, base=BASE, extra=b""):
    """The LREG region and Field of AGX0 as iasl encodes them."""
    def field(name, bits):
        return name + (bytes((bits,)) if bits < 64 else bytes((0x40 | (bits & 15), bits >> 4)))
    names = [(b"LMAG", 32), (b"LVER", 32), (b"LVAL", 32), (b"\0", 32)]
    names += [(b"LIPL", 32), (b"LIPH", 32)] if split else [(b"LIPL", 64)]
    body = b"LREG" + bytes((access,)) + b"".join(field(n, b) for n, b in names)
    region = b"\x5b\x80LREG\x00\x0e" + base.to_bytes(8, "little") + b"\x0a\x28"
    return b"APPL0002" + region + b"\x5b\x81" + bytes((len(body) + 1,)) + body + extra


def mu_source():
    for path in (os.environ.get("J313_MU_SOURCE"), ROOT / "mu"):
        if path and (Path(path) / PEI).is_file():
            return Path(path)
    return None


class GpuOffWidthTests(unittest.TestCase):
    def test_two_dword_halves_pass(self):
        self.assertEqual(verify(aml()), 1)

    def test_every_other_way_to_read_the_base_fails(self):
        cases = {
            "qword access": aml(access=4), "any access": aml(access=0), "one 64-bit field": aml(split=False),
            "moved region": aml(base=BASE + 0x10), "no region": b"APPL0002",
            "second pointer": aml(extra=b"\x0e" + (BASE + 0x10).to_bytes(8, "little")),
            "second use": aml(extra=b"LREG"),
        }
        for name, data in cases.items():
            with self.subTest(name), self.assertRaises(WidthContractError):
                verify(data)

    def test_standing_mu_binary(self):
        common = subprocess.run(["git", "-C", str(ROOT), "rev-parse", "--path-format=absolute", "--git-common-dir"],
                                capture_output=True, text=True, check=False).stdout.strip()
        image = Path(common).parent / STANDING_MU
        if not image.is_file():
            self.skipTest("standing Mu FD not on this machine")
        self.assertGreaterEqual(verify(expand_image(image.read_bytes())), 1)

    def test_pei_reads_the_base_once_as_64_bits(self):
        source = mu_source()
        if source is None:
            self.skipTest("Mu source not checked out (set J313_MU_SOURCE)")
        text = (source / PEI).read_text()
        reads = re.findall(r"MmioRead(\d+)\s*\(\s*AGX_LOCAL_BROKER_BASE(?:\s*\+\s*(\w+))?\s*\)", text)
        widths = {}
        for width, offset in reads:
            widths.setdefault(int(offset or "0", 0), set()).add(int(width))
        self.assertEqual(widths, {0x0: {32}, 0x4: {32}, 0x8: {32}, 0x10: {64}, 0x18: {64}, 0x20: {64}})


if __name__ == "__main__":
    unittest.main()
